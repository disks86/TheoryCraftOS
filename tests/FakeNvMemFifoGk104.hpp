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

// Host test model of the PFIFO, PBDMA and MMU of a GK104 (Kepler, KEPLER_CHANNEL_GPFIFO_A 0xa06f), written from
// docs/Hardware/Nvidia/MemoryAndFifo.md (sections 5.2, 5.3, 5.7, 5.8, 5.10, 6.4, 7.6, 7.8, 7.10, 9.4, 9.5.2, 10.2-10.11, 14.4, 14.6), the
// Tables companion (gk104 fault engines, hub clients, fault reasons, PBDMA INTR_0 names) and the HostClasses companion (0xa06f), not from
// the unit's code. It is a second reading of the document, so a test that runs the unit against it checks the unit against the document
// twice. It is NOT the hardware.
//
// What it models: 32 MiB of VRAM; BAR0 (built on drivertest::RegisterModel, so every driver access is logged and can be checked with
// wrote_in_order); BAR1 as a virtual space translated through the BAR1 instance block (0x001704) and its page tables; the GF100-family
// two-level page tables with the dual PDE, the LPT "use the small-page table" marker and a TLB that only an invalidate (0x100cbc or the
// MEM_OP host method) empties; channel RAM (0x800000 + 8c) and channel control (0x800004 + 8c); RAMFC and USERD in memory; two runlists
// (0x002270/0x002274, status 0x002284 + 8r) served by one PBDMA each (0x002390 + 4p); the GPFIFO fetch and the GF100-format method decoder;
// the 0xa06f host methods (SET_OBJECT, NOP, SEMAPHOREA-D, NON_STALL_INTERRUPT, FB_FLUSH, MEM_OP, SET_REFERENCE, CRC_CHECK, YIELD); engine
// methods delivered to the runlist's engine (GR on runlist 0, CE0 on runlist 1), software methods (SET_OBJECT engine 0x1f) through PBDMA
// INTR_0 DEVICE with METHOD0/DATA0; MMU faults into the PFIFO fault units (0x002800 + 0x10u, 0x00259c); the PFIFO interrupt register;
// runlist block (0x002630), preempt (0x002634), fault clear (0x00262c), PBDMA status (0x003080 + 4p), engine status (0x002640 + 8e);
// PTOP (0x022700) describing GR and CE0.
//
// Assumptions of this model (where the document is silent or ambiguous):
//  1. The PBDMA polls USERD GP_PUT. The model runs only when run() is called, or (auto_run, the default) after each write to BAR1 and after
//     the PFIFO writes that can let work proceed (channel enable, runlist submit, unblock, fault clear, a PBDMA interrupt acknowledge).
//  2. GP_GET is written back to USERD +0x88 after each GPFIFO entry is finished; TOP_LEVEL_GET (+0x58/+0x5c, bit 31 valid) then holds the
//     address one past the last word of that entry's segment.
//  3. The PBDMA reads USERD at the address in RAMFC 0x08/0x0c. It must be the VRAM address that BAR1 maps at 0x002254's array slot of the
//     channel (USERD base + 0x200 x channel): a mismatch is recorded as a violation.
//  4. ACQ_GEQ compares unsigned (word >= payload). An unsatisfied acquire without ACQUIRE_SWITCH stops the whole PBDMA (no other channel of
//     the runlist runs); with ACQUIRE_SWITCH the PBDMA moves on to the next channel and retries later. No acquire timeout is modelled.
//  5. A software method stops the PBDMA with INTR_0 bit 23 and the method in METHOD0/DATA0. When INTR_0 is acknowledged the PBDMA executes
//     METHOD0 if its VALID bit (31) is set (so a driver that does not replace it with the NOP method 0x008 gets the method again), then goes
//     on with the stream.
//  6. A fatal PBDMA error (any bit of 0xc67fe000) or an MMU fault halts the channel: it runs no more until it is unbound. The PBDMA keeps the
//     channel (PBDMA status busy, 0x2000) until the channel is disabled and the runlist is blocked or the channel is no longer on it;
//     switch `pbdma_hang` keeps it busy forever.
//  7. While a runlist has an MMU fault pending (set by a fault of one of its channels) it schedules nothing, until 0x00262c clears it.
//  8. A fault by the host (a semaphore access, a GPFIFO or pushbuffer fetch) is reported by fault unit HOST(p) = 7 + p with hub client HOST
//     (6); a BAR1 access by unit BAR1 (4) with hub client HOST_CPU (7). Each unit holds one fault: a second fault on a pending unit sets
//     DROPPED_MMU_FAULT (INTR bit 27) and is lost.
//  9. Walk (9.5.2, Kepler): no PDE aperture -> PDE (0); a valid LPT entry -> the big page, BOTH_PTES_VALID (0xe) if the SPT entry is valid
//     too; the LPT marker 0x2, or no big-page table -> the SPT; an invalid LPT entry without the marker -> PTE (2); an invalid SPT entry ->
//     PTE; a VA above the instance block's limit (0x208/0x20c) -> VA_LIMIT_VIOLATION (3); a write to a read-only PTE -> RO_VIOLATION (6);
//     anything but VRAM (PDB target, PDE or PTE aperture) -> UNSUPPORTED_APERTURE (0xa); an unbound or invalid PDB -> UNBOUND_INST_BLOCK.
// 10. Engine status (0x002640 + 8e) of an engine that ran methods of channel c reads c in [11:0] (previous id, context valid, not busy); a
//     reset engine reads 0, which the 5.7 layout cannot tell from "channel 0 loaded": tests use channel ids from 1.
// 11. A runlist submit takes effect at once (the PBDMA schedules from the new list); its pending bit reads set for `runlist_pending_reads`
//     reads of the status register, then clears and raises the RUNLIST interrupt (INTR bit 30, 0x002a00 bit r). `runlist_stuck` never
//     clears it. A preempt's pending bit (0x002634 bit 20) reads set once, or forever with `preempt_stuck`.
// 12. Unbinding a channel that is still enabled raises BIND_ERROR (INTR bit 0) with code 3 UNBIND_WHILE_RUNNING in 0x00252c.
// 13. The 16-byte semaphore release writes the PTIMER time in nanoseconds (the time source's microseconds x 1000).
// 14. Only VRAM is modelled. Every structure (instance blocks, page tables, runlists, rings, pushbuffers, USERD) lives in it.
#pragma once
#include <stdint.h>
#include <string.h>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"

namespace nvmftest {

class FakeNvMemFifoGk104 final : public drivertest::RegisterModel {
 public:
  static constexpr uint64_t kVramBytes = 32ull << 20;
  static constexpr uint32_t kChannels = 128;
  static constexpr uint32_t kPbdmas = 2;
  static constexpr uint32_t kRunlists = 2;
  static constexpr uint32_t kEngines = 2;        // 0 GR (runlist 0), 1 CE0 (runlist 1)
  static constexpr uint32_t kGrFaultId = 0x00, kCe0FaultId = 0x15, kBar1FaultUnit = 0x04, kHostFaultUnit0 = 0x07;
  static constexpr uint32_t kHubHost = 0x06, kHubHostCpu = 0x07;
  static constexpr uint32_t kFatalMask = 0xc67fe000u;
  static constexpr uint32_t kIntrDevice = 0x00800000u, kIntrMethod = 0x00200000u, kIntrPbentry = 0x00040000u, kIntrGpentry = 0x00008000u,
                            kIntrGpptr = 0x00004000u, kIntrSemaphore = 0x02000000u, kIntrSignature = 0x80000000u;
  enum Reason : uint32_t { kPde = 0, kPte = 2, kVaLimit = 3, kUnbound = 4, kReadOnly = 6, kAperture = 0xa, kBothValid = 0xe };

  struct EngineMethod {
    uint32_t channel, subchannel, method, data;
  };
  struct Region {
    uint64_t address = 0;
    ::ByteView view;
  };

  explicit FakeNvMemFifoGk104(const hardware::driver::ITimeSource* time = nullptr)
      : RegisterModel("gk104", 0x1000000), time_(time), vram_(kVramBytes, 0), bar1_(*this), tables_(*this) {
    define(0x002100).write_one_to_clear();
    define(0x00259c).write_one_to_clear();
    define(0x002a00).write_one_to_clear();
    for (uint32_t p = 0; p < kPbdmas; ++p) {
      define(pbdma(p) + 0x108).write_one_to_clear();
      define(pbdma(p) + 0x148).write_one_to_clear();
      define(0x002390 + 4 * p).reset_value(1u << p).read_only();
    }
    // PTOP (5.10): GR (type 0, engine 0, runlist 0, interrupt 12, reset 12, fault id 0), CE0 (type 1, engine 1, runlist 1, interrupt 5,
    // reset 6, fault id 0x15). Each record: TYPE, ENUM, DATA, bit 31 on every word but the last.
    const uint32_t ptop[] = {
        0x80000000u | (0u << 2) | 3,
        0x80000000u | 2 | 0x20 | (0u << 26) | 0x10 | (0u << 21) | 0x08 | (12u << 15) | 0x04 | (12u << 9),
        1 | 0x04 | (kGrFaultId << 3),
        0x80000000u | (1u << 2) | 3,
        0x80000000u | 2 | 0x20 | (1u << 26) | 0x10 | (1u << 21) | 0x08 | (5u << 15) | 0x04 | (6u << 9),
        1 | 0x04 | (kCe0FaultId << 3),
    };
    for (uint32_t i = 0; i < 64; ++i) define(0x022700 + 4 * i).reset_value(i < sizeof(ptop) / 4 ? ptop[i] : 0).read_only();
  }

  // ---- Memory ----
  Region vram_alloc(uint64_t bytes, uint32_t align = 4096) {
    std::lock_guard<std::mutex> g(m_);
    next_ = (next_ + align - 1) & ~uint64_t(align - 1);
    Region r;
    if (next_ + bytes > kVramBytes) return r;
    r.address = next_;
    r.view = ::ByteView(vram_.data() + next_, bytes);
    next_ += bytes;
    return r;
  }
  uint32_t vram32(uint64_t a) const {
    std::lock_guard<std::mutex> g(m_);
    return rd32(a);
  }
  void set_vram32(uint64_t a, uint32_t v) {
    std::lock_guard<std::mutex> g(m_);
    wr32(a, v);
  }
  hardware::nv_memfifo::INvMemFifoTableMemory& tables() { return tables_; }
  hardware::driver::IRegisterSpace& bar1() { return bar1_; }

  // ---- Running ----
  bool auto_run = true;
  bool pbdma_hang = false;
  bool preempt_stuck = false;
  bool runlist_stuck = false;
  uint32_t runlist_pending_reads = 2;

  // The GPU fell off the bus: BAR0 answers all-ones and drops writes (RegisterModel::set_dead), and nothing runs.
  void power_off(bool gone) {
    {
      std::lock_guard<std::mutex> g(m_);
      gone_ = gone;
    }
    set_dead(gone);
  }

  void run() {
    std::lock_guard<std::mutex> g(m_);
    schedule();
  }
  // What the PMC reset of an engine does here: its context is gone.
  void reset_engine(uint32_t engine) {
    std::lock_guard<std::mutex> g(m_);
    if (engine < kEngines) engine_loaded_[engine] = 0, ++engine_resets_[engine];
  }

  // ---- Observation ----
  std::vector<EngineMethod> engine_methods(uint32_t engine) const {
    std::lock_guard<std::mutex> g(m_);
    return engine < kEngines ? engine_methods_[engine] : std::vector<EngineMethod>();
  }
  std::vector<std::string> model_violations() const {
    std::lock_guard<std::mutex> g(m_);
    return violations_;
  }
  uint32_t non_stall_count() const {
    std::lock_guard<std::mutex> g(m_);
    return non_stall_;
  }
  uint32_t engine_resets(uint32_t engine) const {
    std::lock_guard<std::mutex> g(m_);
    return engine < kEngines ? engine_resets_[engine] : 0;
  }
  bool halted(uint32_t channel) const {
    std::lock_guard<std::mutex> g(m_);
    return channel < kChannels && ch_[channel].halted;
  }
  uint32_t software_interrupts() const {
    std::lock_guard<std::mutex> g(m_);
    return software_interrupts_;
  }
  uint64_t tlb_size() const {
    std::lock_guard<std::mutex> g(m_);
    return tlb_.size();
  }
  uint32_t invalidates() const {
    std::lock_guard<std::mutex> g(m_);
    return invalidates_;
  }

  // ---- hardware::driver::IRegisterSpace (BAR0) ----
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    {
      std::lock_guard<std::mutex> g(m_);
      refresh(offset);
    }
    return RegisterModel::read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    RegisterModel::write(offset, bytes, value);
    std::lock_guard<std::mutex> g(m_);
    if (dead()) return;
    if (written(offset, static_cast<uint32_t>(value)) && auto_run) schedule();
  }

 private:
  struct Channel {
    bool bound = false;
    uint64_t instance = 0;
    bool enabled = false;
    uint32_t runlist_field = 0;
    bool halted = false;
    bool pbdma_faulted = false;
    bool userd_checked = false;
    uint32_t gp_get = 0;
    // The segment being decoded.
    bool in_segment = false;
    uint64_t seg_address = 0;
    uint32_t seg_words = 0;
    uint32_t seg_pos = 0;
    // The method decoder.
    uint32_t mode = 0;           // 0 header expected, 1 increasing, 3 non-increasing, 5 increase once
    uint32_t method = 0, subc = 0, remaining = 0;
    bool first = true;
    uint32_t sem_hi = 0, sem_lo = 0, sem_payload = 0, mem_op_a = 0;
    uint32_t engine_of_subc[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  };
  struct Pbdma {
    bool interrupt_stall = false;   // waiting for INTR_0 to be acknowledged
    bool holds = false;
    uint32_t channel = 0;
    bool blocking = false;          // an acquire without ACQUIRE_SWITCH holds the PBDMA on `channel`
  };
  struct Runlist {
    std::vector<uint32_t> channels;
    uint32_t pending_reads = 0;
    bool pending = false;
    bool faulted = false;
  };
  enum class Step { Done, Stall, StallBlock, Stop };
  struct Walk {
    bool ok = false;
    uint64_t physical = 0;
    uint32_t reason = 0;
  };

  class Bar1 final : public hardware::driver::IRegisterSpace {
   public:
    explicit Bar1(FakeNvMemFifoGk104& m) : m_(m) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override { return m_.bar1_access(offset, bytes, false, 0); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override { m_.bar1_access(offset, bytes, true, value); }
    uint64_t length() const override { return 256ull << 20; }

   private:
    FakeNvMemFifoGk104& m_;
  };
  class Tables final : public hardware::nv_memfifo::INvMemFifoTableMemory {
   public:
    explicit Tables(FakeNvMemFifoGk104& m) : m_(m) {}
    bool allocate_table(uint64_t bytes, uint32_t align, hardware::nv_memfifo::NvMemFifoTable* out) override {
      Region r = m_.vram_alloc(bytes, align);
      if (r.view.size() == 0) return false;
      memset(r.view.data(), 0x5a, bytes);   // garbage: the space must write every entry
      out->address = r.address;
      out->aperture = hardware::nv_memfifo::NvMemFifoAperture::Vram;
      out->view = r.view;
      out->handle = r.address;
      ++live;
      return true;
    }
    void free_table(const hardware::nv_memfifo::NvMemFifoTable&) override { --live; }
    int64_t live = 0;

   private:
    FakeNvMemFifoGk104& m_;
  };

  static uint64_t pbdma(uint32_t p) { return 0x040000 + 0x2000ull * p; }
  bool dead() const { return gone_; }

  // ---- VRAM ----
  uint32_t rd32(uint64_t a) const {
    if (a > kVramBytes - 4) return 0xffffffffu;
    uint32_t v;
    memcpy(&v, vram_.data() + a, 4);
    return v;
  }
  void wr32(uint64_t a, uint32_t v) {
    if (a > kVramBytes - 4) {
      violations_.push_back("VRAM write past the end at " + std::to_string(a));
      return;
    }
    memcpy(vram_.data() + a, &v, 4);
  }
  uint64_t rd64(uint64_t a) const { return rd32(a) | (uint64_t(rd32(a + 4)) << 32); }

  // ---- MMU (9.4, 9.5.2) ----
  // Translates `va` through the instance block at `inst`; fills the TLB.
  Walk translate(uint64_t inst, uint64_t va, bool write) {
    Walk w;
    const uint32_t pdb_lo = rd32(inst + 0x200);
    const uint64_t pdb = (pdb_lo & 0xfffff000u) | (uint64_t(rd32(inst + 0x204)) << 32);
    if (pdb_lo == 0 && rd32(inst + 0x204) == 0) return w.reason = kUnbound, w;
    if ((pdb_lo & 3) != 0) return w.reason = (pdb_lo & 3) == 1 ? kUnbound : kAperture, w;
    const uint64_t limit = rd32(inst + 0x208) | (uint64_t(rd32(inst + 0x20c)) << 32);
    if (va > limit) return w.reason = kVaLimit, w;
    const auto hit = tlb_.find({pdb, va >> 12});
    if (hit != tlb_.end()) {
      if (write && hit->second.read_only) return w.reason = kReadOnly, w;
      w.ok = true;
      w.physical = hit->second.page + (va & 0xfff);
      return w;
    }
    const bool big64 = (peek(0x100c80) & 1) != 0;
    const uint32_t big_shift = big64 ? 16 : 17;
    const uint32_t pde_shift = big64 ? 26 : 27;
    if ((va >> 40) != 0) return w.reason = kVaLimit, w;
    const uint64_t pde = rd64(pdb + 8 * (va >> pde_shift));
    const uint32_t ap_big = pde & 3, ap_small = (pde >> 32) & 3;
    if (ap_big == 0 && ap_small == 0) return w.reason = kPde, w;
    const uint64_t in_pde = va & ((1ull << pde_shift) - 1);
    const uint64_t big_table = ((pde >> 4) & 0x0fffffffu) << 12, small_table = (pde >> 36) << 12;
    uint64_t pte = 0;
    uint32_t page_shift = 12;
    bool use_small = true;
    if (ap_big != 0) {
      if (ap_big != 1) return w.reason = kAperture, w;
      const uint64_t lpte = rd64(big_table + 8 * (in_pde >> big_shift));
      if (lpte & 1) {
        if (ap_small == 1 && (rd64(small_table + 8 * (in_pde >> 12)) & 1)) return w.reason = kBothValid, w;
        pte = lpte, page_shift = big_shift, use_small = false;
      } else if (lpte != 0x2) {
        return w.reason = kPte, w;
      }
    }
    if (use_small) {
      if (ap_small == 0) return w.reason = kPde, w;
      if (ap_small != 1) return w.reason = kAperture, w;
      pte = rd64(small_table + 8 * (in_pde >> 12));
    }
    if ((pte & 1) == 0) return w.reason = kPte, w;
    if (((pte >> 33) & 3) != 0) return w.reason = kAperture, w;
    const bool read_only = (pte & 4) != 0;
    if (write && read_only) return w.reason = kReadOnly, w;
    const uint64_t page = ((pte >> 4) & 0x1ffffffu) << 12;
    const uint64_t at = page + (va & ((1ull << page_shift) - 1));
    tlb_[{pdb, va >> 12}] = {at & ~0xfffull, read_only};
    w.ok = true;
    w.physical = at;
    return w;
  }
  void invalidate(bool all_pdb, uint64_t pdb) {
    ++invalidates_;
    for (auto it = tlb_.begin(); it != tlb_.end();) it = (all_pdb || it->first.first == pdb) ? tlb_.erase(it) : std::next(it);
  }
  void mmu_fault(uint32_t unit, uint64_t inst, uint64_t va, bool write, uint32_t reason, uint32_t client) {
    if (peek(0x00259c) & (1u << unit)) {
      poke_bits(0x002100, 1u << 27);
      return;
    }
    const uint64_t u = 0x002800 + 0x10ull * unit;
    poke(u + 0x0, inst >> 12);
    poke(u + 0x4, static_cast<uint32_t>(va));
    poke(u + 0x8, static_cast<uint32_t>(va >> 32));
    poke(u + 0xc, (client << 8) | (write ? 0x80u : 0) | 0x40u | reason);
    poke_bits(0x00259c, 1u << unit);
    poke_bits(0x002100, 1u << 28);
  }

  // ---- BAR1 ----
  uint64_t bar1_access(uint64_t offset, uint8_t bytes, bool write, uint64_t value) {
    std::lock_guard<std::mutex> g(m_);
    const uint32_t bind = static_cast<uint32_t>(peek(0x001704));
    if (dead()) return 0xffffffffffffffffull >> (64 - 8 * (bytes > 8 ? 8 : bytes));
    if (bytes == 8 && (offset & 7) == 0) {
      // Two 32-bit accesses, low word first.
      if (!write) return bar1_word(offset, false, 0) | (uint64_t(bar1_word(offset + 4, false, 0)) << 32);
      bar1_word(offset, true, static_cast<uint32_t>(value));
      bar1_word(offset + 4, true, static_cast<uint32_t>(value >> 32));
      if (auto_run) schedule();
      return 0;
    }
    if (bytes != 4 || (offset & 3)) {
      violations_.push_back("BAR1 access at " + std::to_string(offset) + " not 32-bit");
      return 0xffffffffu;
    }
    const uint32_t v = bar1_word(offset, write, static_cast<uint32_t>(value));
    if (write && auto_run) schedule();
    return v;
  }
  uint32_t bar1_word(uint64_t offset, bool write, uint32_t value) {
    const uint32_t bind = static_cast<uint32_t>(peek(0x001704));
    if (!(bind & 0x80000000u) || ((bind >> 28) & 3) != 0) {
      violations_.push_back("BAR1 access at " + std::to_string(offset) + " without a VRAM binding");
      return 0xffffffffu;
    }
    const uint64_t inst = uint64_t(bind & 0x0fffffffu) << 12;
    const Walk w = translate(inst, offset, write);
    if (!w.ok) {
      mmu_fault(kBar1FaultUnit, inst, offset, write, w.reason, kHubHostCpu);
      return 0;
    }
    if (!write) return rd32(w.physical);
    wr32(w.physical, value);
    return 0;
  }

  // ---- BAR0 side effects ----
  void refresh(uint64_t offset) {
    if (offset == 0x002100) {
      uint32_t pending = 0;
      for (uint32_t p = 0; p < kPbdmas; ++p) pending |= pbdma_pending(p);
      poke_bits(0x002100, pending ? (1u << 29) : 0, pending ? 0 : (1u << 29));
    } else if (offset == 0x0025a0) {
      uint32_t mask = 0;
      for (uint32_t p = 0; p < kPbdmas; ++p) mask |= (pbdma_pending(p) ? 1u : 0u) << p;
      poke(0x0025a0, mask);
    } else if (offset >= 0x002284 && offset < 0x002284 + 8 * kRunlists && ((offset - 0x002284) & 7) == 0) {
      Runlist& r = rl_[(offset - 0x002284) / 8];
      if (r.pending && !runlist_stuck) {
        if (r.pending_reads > 0) --r.pending_reads;
        else r.pending = false, poke_bits(0x002a00, 1u << ((offset - 0x002284) / 8)), poke_bits(0x002100, 1u << 30);
      }
      poke(offset, r.pending ? (1u << 20) : 0);
    } else if (offset == 0x002634) {
      const uint64_t v = peek(0x002634);
      if ((v & (1u << 20)) && !preempt_stuck) {
        if (preempt_reads_ > 0) --preempt_reads_;
        else poke(0x002634, v & ~(1ull << 20));
      }
    } else if (offset >= 0x002640 && offset < 0x002640 + 8 * kEngines && ((offset - 0x002640) & 7) == 0) {
      poke(offset, engine_loaded_[(offset - 0x002640) / 8] & 0xfff);
    } else if (offset >= 0x003080 && offset < 0x003080 + 4 * kPbdmas && (offset & 3) == 0) {
      const uint32_t p = static_cast<uint32_t>((offset - 0x003080) / 4);
      release_pbdma(p);
      poke(offset, (pb_[p].holds || pb_[p].interrupt_stall) ? 0x2000u : 0u);
    } else if (offset == 0x000204) {
      poke(0x000204, peek(0x000204) & ((1u << kPbdmas) - 1));                     // the PBDMAs present
    } else if (offset == 0x100c80) {
      poke(0x100c80, (peek(0x100c80) & 0x0000ffffu & ~0x8000u) | 0x00208000u);   // queue space 32, queue empty
    } else if (offset == 0x070000) {
      poke(0x070000, 0);                                                         // the BAR flush is done at once
    } else if (offset >= 0x800004 && offset < 0x800004 + 8ull * kChannels && ((offset - 0x800004) & 7) == 0) {
      const uint32_t c = static_cast<uint32_t>((offset - 0x800004) / 8);
      const Channel& ch = ch_[c];
      bool held = false;
      for (const Pbdma& p : pb_) held |= p.holds && p.channel == c;
      poke(offset, (ch.enabled ? 1u : 0u) | (ch.runlist_field << 16) | (ch.pbdma_faulted ? (1u << 22) : 0u) | (held ? (5u << 24) | (1u << 28) : 0u));
    } else {
      for (uint32_t p = 0; p < kPbdmas; ++p)
        if (offset == pbdma(p) + 0x120) poke(offset, pb_[p].holds ? pb_[p].channel : 0);
    }
  }
  bool pbdma_pending(uint32_t p) const {
    return ((peek(pbdma(p) + 0x108) & peek(pbdma(p) + 0x10c)) | (peek(pbdma(p) + 0x148) & peek(pbdma(p) + 0x14c))) != 0;
  }
  bool on_runlist(uint32_t r, uint32_t c) const {
    for (uint32_t x : rl_[r].channels)
      if (x == c) return true;
    return false;
  }
  void release_pbdma(uint32_t p) {
    Pbdma& pb = pb_[p];
    if (!pb.holds || pb.interrupt_stall || pbdma_hang) return;
    const Channel& ch = ch_[pb.channel];
    const bool blocked = (peek(0x002630) >> p) & 1;
    if (!ch.enabled && (blocked || !on_runlist(p, pb.channel))) pb.holds = false;
  }

  // Returns whether work may now proceed.
  bool written(uint64_t offset, uint32_t v) {
    if (offset == 0x002274) {
      const uint32_t r = (v >> 20) & 0xf, count = v & 0xffff;
      if (r >= kRunlists) return violations_.push_back("runlist submit for runlist " + std::to_string(r)), false;
      const uint32_t base = static_cast<uint32_t>(peek(0x002270));
      const uint32_t target = (base >> 28) & 3;
      if (target != 0) violations_.push_back("runlist outside VRAM (target " + std::to_string(target) + ")");
      const uint64_t address = uint64_t(base & 0x0fffffffu) << 12;
      Runlist& rl = rl_[r];
      rl.channels.clear();
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t c = rd32(address + 8 * i), w1 = rd32(address + 8 * i + 4);
        if (w1 != 0 || c >= kChannels) violations_.push_back("bad GK104 runlist entry " + std::to_string(i) + " of runlist " + std::to_string(r));
        else if (!ch_[c].bound) violations_.push_back("runlist names unbound channel " + std::to_string(c));
        else rl.channels.push_back(c);
      }
      rl.pending = true;
      rl.pending_reads = runlist_pending_reads;
      return true;
    }
    if (offset == 0x002634) {
      if (v & 0x01000000u) violations_.push_back("TSG preempt on GK104 (no TSGs before GK110)");
      poke(0x002634, (v & 0x00ffffffu) | (1u << 20));
      preempt_reads_ = 1;
      return false;
    }
    if (offset == 0x00262c) {
      for (uint32_t r = 0; r < kRunlists; ++r)
        if (v & (1u << r)) rl_[r].faulted = false;
      return true;
    }
    if (offset == 0x002630) return true;
    if (offset == 0x100cbc && (v & 0x80000000u)) {
      if (!(v & 1)) violations_.push_back("targeted (not ALL_VA) invalidate");
      invalidate((v & 2) != 0, (peek(0x100cb8) >> 4) << 12);
      poke(0x100cbc, v & ~0x80000000u);
      return false;
    }
    for (uint32_t p = 0; p < kPbdmas; ++p) {
      if (offset == pbdma(p) + 0x108 && pb_[p].interrupt_stall && !pbdma_pending(p)) {
        pb_[p].interrupt_stall = false;
        resume_method0(p);
        return true;
      }
    }
    if (offset >= 0x800000 && offset < 0x800000 + 8ull * kChannels) {
      const uint32_t c = static_cast<uint32_t>((offset - 0x800000) / 8);
      Channel& ch = ch_[c];
      if ((offset & 7) == 0) {
        if (v & 0x80000000u) {
          if (((v >> 28) & 3) != 0) violations_.push_back("instance block outside VRAM");
          if (ch.bound && ch.instance != (uint64_t(v & 0x0fffffffu) << 12)) violations_.push_back("rebinding bound channel " + std::to_string(c));
          ch.bound = true;
          ch.instance = uint64_t(v & 0x0fffffffu) << 12;
        } else {
          if (ch.enabled) {
            poke_bits(0x002100, 1u << 0);
            poke(0x00252c, 3);   // UNBIND_WHILE_RUNNING
          }
          for (Runlist& r : rl_)
            for (uint32_t x : r.channels)
              if (x == c) violations_.push_back("unbinding channel " + std::to_string(c) + " still on a runlist");
          ch = Channel();
        }
        return false;
      }
      ch.runlist_field = (v >> 16) & 0xf;
      if (v & (1u << 10)) ch.enabled = true;
      if (v & (1u << 11)) ch.enabled = false;
      return (v & (1u << 10)) != 0;
    }
    return false;
  }

  // ---- PBDMA ----
  void schedule() {
    for (int round = 0; round < 64; ++round) {
      bool progress = false;
      for (uint32_t r = 0; r < kRunlists; ++r) {
        const uint32_t p = r;   // 0x002390 + 4p: PBDMA p serves runlist p
        release_pbdma(p);
        if (rl_[r].faulted || ((peek(0x002630) >> r) & 1) || pb_[p].interrupt_stall) continue;
        if (pb_[p].holds && ch_[pb_[p].channel].halted) continue;   // stuck on a dead channel until recovery
        std::vector<uint32_t> list = rl_[r].channels;
        if (pb_[p].blocking) {
          const uint32_t c = pb_[p].channel;
          if (ch_[c].enabled && on_runlist(r, c)) list.assign(1, c);
          else pb_[p].blocking = false;
        }
        for (uint32_t c : list) {
          Channel& ch = ch_[c];
          if (!ch.bound || !ch.enabled || ch.halted) continue;
          const uint32_t before = ch.gp_get + ch.seg_pos;
          const Step s = run_channel(p, r, c);
          progress |= ch.gp_get + ch.seg_pos != before;
          pb_[p].blocking = s == Step::StallBlock;
          if (s == Step::Stall) pb_[p].holds = false;   // ACQUIRE_SWITCH: the PBDMA switches the channel out
          if (s == Step::StallBlock || s == Step::Stop) break;
        }
      }
      if (!progress) return;
    }
  }

  Step error(uint32_t p, uint32_t c, uint32_t bits, uint32_t method0, uint32_t data0) {
    poke_bits(pbdma(p) + 0x108, bits);
    poke(pbdma(p) + 0x0c0, method0);
    poke(pbdma(p) + 0x0c4, data0);
    pb_[p].holds = true, pb_[p].channel = c, pb_[p].interrupt_stall = true;
    if (bits & kFatalMask) ch_[c].halted = true;
    return Step::Stop;
  }
  Step fault(uint32_t p, uint32_t r, uint32_t c, uint64_t va, bool write, uint32_t reason) {
    mmu_fault(kHostFaultUnit0 + p, ch_[c].instance, va, write, reason, kHubHost);
    ch_[c].halted = true;
    ch_[c].pbdma_faulted = true;
    rl_[r].faulted = true;
    pb_[p].holds = true, pb_[p].channel = c;
    return Step::Stop;
  }

  Step run_channel(uint32_t p, uint32_t r, uint32_t c) {
    Channel& ch = ch_[c];
    const uint64_t inst = ch.instance;
    pb_[p].holds = true, pb_[p].channel = c;
    if ((rd32(inst + 0x10) & 0xffff) != 0xface) return error(p, c, kIntrSignature, 0, 0);
    if ((rd32(inst + 0xe8) & 0xfff) != c) violations_.push_back("RAMFC 0xe8 does not hold channel " + std::to_string(c));
    const uint32_t userd_lo = rd32(inst + 0x08);
    if ((userd_lo & 3) != 0) violations_.push_back("USERD outside VRAM");
    const uint64_t userd = (userd_lo & ~0x1ffu) | (uint64_t(rd32(inst + 0x0c)) << 32);
    if (!ch.userd_checked) {
      ch.userd_checked = true;
      const uint32_t base = static_cast<uint32_t>(peek(0x002254));
      const uint32_t bind = static_cast<uint32_t>(peek(0x001704));
      const Walk w = translate(uint64_t(bind & 0x0fffffffu) << 12, (uint64_t(base & 0x0fffffffu) << 12) + 0x200ull * c, false);
      if (!(base & 0x10000000u) || !w.ok || w.physical != userd)
        violations_.push_back("RAMFC USERD of channel " + std::to_string(c) + " is not its BAR1 array slot");
    }
    const uint64_t gp_base = (rd32(inst + 0x48) & ~7u) | (uint64_t(rd32(inst + 0x4c) & 0xff) << 32);
    const uint32_t entries = 1u << ((rd32(inst + 0x4c) >> 16) & 0x1f);
    for (;;) {
      if (!ch.in_segment) {
        const uint32_t gp_put = rd32(userd + 0x8c);
        if (gp_put >= entries) return error(p, c, kIntrGpptr, 0, gp_put);
        if (ch.gp_get == gp_put) {
          pb_[p].holds = false;
          return Step::Done;
        }
        const Walk w0 = translate(inst, gp_base + 8ull * ch.gp_get, false);
        if (!w0.ok) return fault(p, r, c, gp_base + 8ull * ch.gp_get, false, w0.reason);
        const uint32_t e0 = rd32(w0.physical), e1 = rd32(w0.physical + 4);
        const uint32_t length = (e1 >> 10) & 0x1fffff;
        if (length == 0) {
          const uint32_t opcode = e1 & 0xff;
          if (opcode != 0 && opcode != 2 && opcode != 3) return error(p, c, kIntrGpentry, e0, e1);
          next_entry(ch, userd, entries, 0);
          continue;
        }
        const uint64_t address = (e0 & ~3u) | (uint64_t(e1 & 0xff) << 32);
        if (address + 4ull * length > (1ull << 40)) return error(p, c, kIntrGpentry, e0, e1);
        if ((e0 & 1) && !((rd32(inst + 0x94) >> 28) & 1)) {   // conditional fetch with the subdevice inactive: a NOP
          next_entry(ch, userd, entries, 0);
          continue;
        }
        ch.in_segment = true, ch.seg_address = address, ch.seg_words = length, ch.seg_pos = 0;
      }
      while (ch.seg_pos < ch.seg_words) {
        const uint64_t va = ch.seg_address + 4ull * ch.seg_pos;
        const Walk w = translate(inst, va, false);
        if (!w.ok) return fault(p, r, c, va, false, w.reason);
        const uint32_t word = rd32(w.physical);
        bool end = false;
        const Step s = decode(p, r, c, userd, word, &end);
        if (s != Step::Done) return s;
        if (end) break;
      }
      ch.in_segment = false;
      next_entry(ch, userd, entries, ch.seg_address + 4ull * ch.seg_words);
    }
  }
  void next_entry(Channel& ch, uint64_t userd, uint32_t entries, uint64_t top_level) {
    ch.gp_get = (ch.gp_get + 1) & (entries - 1);
    wr32(userd + 0x88, ch.gp_get);
    if (top_level) {
      wr32(userd + 0x58, static_cast<uint32_t>(top_level));
      wr32(userd + 0x5c, static_cast<uint32_t>((top_level >> 32) & 0xff) | 0x80000000u);
    }
  }

  // One pushbuffer word. Advances seg_pos when the word was consumed.
  Step decode(uint32_t p, uint32_t r, uint32_t c, uint64_t userd, uint32_t word, bool* end) {
    Channel& ch = ch_[c];
    if (ch.remaining == 0) {
      const uint32_t sec = word >> 29, subc = (word >> 13) & 7;
      switch (sec) {
        case 0:
        case 2: {
          const uint32_t tert = (word >> 16) & 3;
          if (tert == 0) {
            ch.mode = sec == 0 ? 1 : 3, ch.remaining = (word >> 18) & 0x7ff, ch.method = word & 0x1ffc, ch.subc = subc;
          } else if (sec == 2) {
            return error(p, c, kIntrPbentry, word, 0);
          }
          break;   // group 0 tertiary 1-3: subdevice-mask operations (one GPU: no effect)
        }
        case 1:
        case 3:
        case 5:
          ch.mode = sec, ch.remaining = (word >> 16) & 0x1fff, ch.method = (word & 0xfff) << 2, ch.subc = subc, ch.first = true;
          break;
        case 4: {
          const Step s = execute(p, r, c, userd, subc, (word & 0xfff) << 2, (word >> 16) & 0x1fff);
          if (s == Step::Stall || s == Step::StallBlock) return s;
          ++ch.seg_pos;
          return s;
        }
        case 7:
          ++ch.seg_pos;
          *end = true;
          return Step::Done;
        default:
          return error(p, c, kIntrPbentry, word, 0);
      }
      ++ch.seg_pos;
      return Step::Done;
    }
    const Step s = execute(p, r, c, userd, ch.subc, ch.method, word);
    if (s == Step::Stall || s == Step::StallBlock) return s;
    ++ch.seg_pos;
    --ch.remaining;
    if (ch.mode == 1) ch.method += 4;
    else if (ch.mode == 5 && ch.first) ch.method += 4, ch.first = false;
    return s;
  }

  Step execute(uint32_t p, uint32_t r, uint32_t c, uint64_t userd, uint32_t subc, uint32_t method, uint32_t data) {
    Channel& ch = ch_[c];
    const uint64_t inst = ch.instance;
    if (method >= 0x100) {
      if (ch.engine_of_subc[subc] == 0x1f) {
        ++software_interrupts_;
        return error(p, c, kIntrDevice, 0x80000000u | (1u << 22) | (subc << 16) | method, data);
      }
      engine_methods_[r].push_back({c, subc, method, data});
      engine_loaded_[r] = c;
      return Step::Done;
    }
    switch (method) {
      case 0x00:
        ch.engine_of_subc[subc] = (data >> 16) & 0x1f;
        return Step::Done;
      case 0x08:
      case 0x24:
      case 0x7c:
      case 0x80:
        return Step::Done;
      case 0x10: ch.sem_hi = data & 0xff; return Step::Done;
      case 0x14: ch.sem_lo = data & ~3u; return Step::Done;
      case 0x18: ch.sem_payload = data; return Step::Done;
      case 0x1c: {
        const uint64_t va = (uint64_t(ch.sem_hi) << 32) | ch.sem_lo;
        const uint32_t op = data & 0xf;
        if (op == 2) {
          const bool four = (data >> 24) & 1;
          const uint32_t words = four ? 1 : 4;
          uint64_t phys[4];
          for (uint32_t i = 0; i < words; ++i) {
            const Walk w = translate(inst, va + 4 * i, true);
            if (!w.ok) return fault(p, r, c, va + 4 * i, true, w.reason);
            phys[i] = w.physical;
          }
          const uint64_t ns = time_ ? time_->now_us() * 1000 : 0;
          wr32(phys[0], ch.sem_payload);
          if (!four) wr32(phys[1], 0), wr32(phys[2], static_cast<uint32_t>(ns)), wr32(phys[3], static_cast<uint32_t>(ns >> 32));
          return Step::Done;
        }
        if (op == 1 || op == 4 || op == 8) {
          const Walk w = translate(inst, va, false);
          if (!w.ok) return fault(p, r, c, va, false, w.reason);
          const uint32_t word = rd32(w.physical);
          const bool ok = op == 1 ? word == ch.sem_payload : op == 4 ? word >= ch.sem_payload : (word & ch.sem_payload) != 0;
          if (ok) return Step::Done;
          return ((data >> 12) & 1) ? Step::Stall : Step::StallBlock;
        }
        return error(p, c, kIntrSemaphore, 0x80000000u | (subc << 16) | method, data);
      }
      case 0x20:
        ++non_stall_;
        poke_bits(0x002100, 1u << 31);
        return Step::Done;
      case 0x28: ch.mem_op_a = data; return Step::Done;
      case 0x2c:
        if ((data >> 27) == 9) invalidate(data & 1, uint64_t((ch.mem_op_a >> 2) & 0x0fffffffu) << 12);
        return Step::Done;
      case 0x50:
        wr32(userd + 0x48, data);
        return Step::Done;
      default:
        return error(p, c, kIntrMethod, 0x80000000u | (subc << 16) | method, data);
    }
  }
  void resume_method0(uint32_t p) {
    const uint32_t m0 = static_cast<uint32_t>(peek(pbdma(p) + 0x0c0));
    Pbdma& pb = pb_[p];
    if (!pb.holds || ch_[pb.channel].halted || !(m0 & 0x80000000u)) return;
    Channel& ch = ch_[pb.channel];
    const uint32_t ud_lo = rd32(ch.instance + 0x08);
    const uint64_t userd = (ud_lo & ~0x1ffu) | (uint64_t(rd32(ch.instance + 0x0c)) << 32);
    poke(pbdma(p) + 0x0c0, m0 & ~0x80000000u);
    (void)execute(p, p, pb.channel, userd, (m0 >> 16) & 7, ((m0 >> 2) & 0xfff) << 2, static_cast<uint32_t>(peek(pbdma(p) + 0x0c4)));
  }

  mutable std::mutex m_;
  const hardware::driver::ITimeSource* time_;
  std::vector<uint8_t> vram_;
  uint64_t next_ = 1ull << 20;   // the first MiB is left alone (VGA and VBIOS areas)
  Bar1 bar1_;
  Tables tables_;
  Channel ch_[kChannels];
  Pbdma pb_[kPbdmas];
  Runlist rl_[kRunlists];
  uint32_t engine_loaded_[kEngines] = {0, 0};
  uint32_t engine_resets_[kEngines] = {0, 0};
  std::vector<EngineMethod> engine_methods_[kEngines];
  struct TlbEntry {
    uint64_t page;
    bool read_only;
  };
  std::map<std::pair<uint64_t, uint64_t>, TlbEntry> tlb_;
  std::vector<std::string> violations_;
  bool gone_ = false;
  uint32_t non_stall_ = 0, software_interrupts_ = 0, invalidates_ = 0, preempt_reads_ = 0;
};

}  // namespace nvmftest
