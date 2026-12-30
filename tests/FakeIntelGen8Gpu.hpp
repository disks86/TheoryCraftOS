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

// Host tests only: a Gen8 GPU for the unit's whole-GT and instance tests, written from docs/Hardware/Intel/Gen8Broadwell.md (sections 4,
// 5, 9.2, 10, 14, 15.4 and the command table of 10.8), not from the driver. It joins
//  - the register BAR (FakeIntelGen8Gt: forcewake wells, GT FIFO, thread status) with the reset handshake, the interrupt banks, the
//    pcode mailbox (Broadwell), the IOSF sideband (Cherryview), fuses and frequency capabilities;
//  - the GGTT window of BAR 0's upper half (64-bit entries; bit 0 present, bits 38:12 the page);
//  - a command streamer per engine that runs what the driver submits through ELSP;
//  - the PCI function (FakeIntelGen8Pci) with GMCH control and BDSM.
//
// Assumptions of this model (each a reading of the document, or a simplification the tests rely on):
//  1. Execution is synchronous: the fourth dword written to an engine's ELSP runs element 0 and then element 1 to their tails at once
//     (inside the register write), so the engine is idle again before the driver's next ELSP write. No lite restore and no preemption.
//  2. A context is found from the descriptor's LRCA: the register state is page 1 of the image; RING_HEAD, RING_TAIL, RING_START,
//     RING_CTL and CONTEXT_CONTROL are found as "register address, value" pairs in it (10.5). Restore inhibit (CONTEXT_CONTROL bit 0)
//     loads nothing and starts the engine's context registers from zero (the hardware keeps them; zero makes a context that should have
//     restored and did not visible). Without it the registers saved in the image are loaded.
//  3. Registers written by MI_LOAD_REGISTER_IMM are context registers of the render engine and treated as masked (16.1: all of the
//     list are). On switch-out they are saved into the image's page 2 (dword 0 the count, then address / value pairs; page 2 is part of
//     the hardware-saved image the document leaves unspecified) and RING_HEAD is written with the tail.
//  4. Commands: MI opcodes below 0x10 are one dword, other MI commands (DW0 & 0x3f) + 2 (MI_LOAD_REGISTER_IMM & 0xff), 2D/3D
//     commands (DW0 & 0xff) + 2 dwords, PIPELINE_SELECT one dword.
//     Acted on: MI_LOAD_REGISTER_IMM, MI_STORE_REGISTER_MEM, MI_STORE_DATA_IMM, PIPE_CONTROL and MI_FLUSH_DW post-sync stores (GGTT or
//     status-page index), MI_SEMAPHORE_WAIT (equal; a wait that would block stops the element: a hang), MI_BATCH_BUFFER_START from the
//     ring (a call) and from a batch (a chain), MI_BATCH_BUFFER_END, MI_USER_INTERRUPT, 3DPRIMITIVE (counted). PPGTT batches and PPGTT
//     stores are not executed (counted as `ppgtt_skipped`).
//  5. CSB entries (low: status, high: context ID) go to status-page dwords 0x10 + 2n and the write pointer to dword 0x1f (Linux's
//     reading, section 19 item 1); CONTEXT_STATUS_PTR writes set the write pointer. Events: idle to active (1), element switch (4) with
//     complete (0x10) between two elements, active to idle (8) with complete at the end.
//  6. An event sets its bank IIR bit only when the bank IER enables it and neither the bank IMR nor the engine IMR masks it; the master
//     register reads its enable bit with the summary bits of the banks whose IIR is not 0 (14.1). IIRs are write-one-to-clear.
//  7. GDRST bits clear themselves at once (unless `gdrst_stuck`), RING_RESET_CTL answers a request with ready-for-reset, MI_MODE
//     STOP_RING sets MODE_IDLE; a reset forgets the engine's context registers and resets its CSB write pointer. An error in RING_ESR
//     (`esr_at_enable`) is cleared only by a reset of that engine, not by the full reset (the case section 7's ESR check is for).
//  8. The render engine's fixed slots of 10.5 for OA (OACTXCONTROL at register-state dwords 0x120 / 0x121, EU_PERF_CNT_CTL0..6 at
//     0x2ce + 2n / 0x2cf + 2n) are part of what the hardware saves in page 1: written on switch-out with the register address and the
//     context's value (0 if never loaded), and loaded from there on a restore that is not inhibited (after page 2's registers).
//  9. MFX and MFD commands do nothing here; a test's media model (`media`) can read them and write the pictures they decode.
// 10. On the render engine every command of a GGTT batch but MI_BATCH_BUFFER_START / END also goes to `render` (the 3D pipeline model of
//     FakeIntelGen8Render.hpp), before this model's own handling of it; false stops the element as a hang would.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen8Gt.hpp"
#include "FakeIntelGen8Pci.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// BAR 0's upper 8 MiB: 2^20 GGTT entries of 8 bytes.
class FakeIntelGen8GttWindow final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint64_t kBytes = 8ull << 20;
  FakeIntelGen8GttWindow() : entries_(kBytes / 8, 0) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(m_);
    if (offset + bytes > kBytes || (bytes != 4 && bytes != 8)) return ~uint64_t{0};
    const uint64_t e = entries_[offset / 8];
    if (bytes == 8) return e;
    return (offset & 4) ? e >> 32 : e & 0xFFFFFFFFu;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (offset + bytes > kBytes || (bytes != 4 && bytes != 8)) return;
    ++writes_;
    uint64_t& e = entries_[offset / 8];
    if (bytes == 8) e = value;
    else if (offset & 4) e = (e & 0xFFFFFFFFu) | (value << 32);
    else e = (e & ~uint64_t{0xFFFFFFFFu}) | (value & 0xFFFFFFFFu);
  }
  uint64_t length() const override { return kBytes; }

  uint64_t entry(uint64_t index) const {
    std::lock_guard<std::mutex> g(m_);
    return index < entries_.size() ? entries_[index] : 0;
  }
  uint64_t writes() const {
    std::lock_guard<std::mutex> g(m_);
    return writes_;
  }
  // The CPU address of GGTT address `ggtt` (DmaArena memory is mapped 1:1), or null for an entry that is not present.
  uint8_t* host(uint64_t ggtt) const {
    const uint64_t e = entry(ggtt >> 12);
    if ((e & 1) == 0) return nullptr;
    return reinterpret_cast<uint8_t*>((e & 0x7FFFFFF000ull) + (ggtt & 0xFFF));
  }

 private:
  mutable std::mutex m_;
  std::vector<uint64_t> entries_;
  uint64_t writes_ = 0;
};

class FakeIntelGen8Gpu {
 public:
  struct EngineModel {
    uint32_t base = 0;
    uint32_t bank = 0, shift = 0, index = 0;
    std::vector<uint32_t> elsp;                  // the dwords of the ELSP write in progress
    uint32_t csb_write = 5;
    std::map<uint32_t, uint32_t> context_registers;
    uint32_t pairs = 0;                          // ELSP pairs run
    uint32_t contexts_run = 0;
    uint32_t restored = 0, inhibited = 0;        // contexts loaded from their image / with restore inhibit
    uint32_t user_interrupts = 0;
    uint32_t primitives = 0;
    std::vector<uint64_t> batches;               // GGTT batch addresses started
    std::vector<uint64_t> lrcas;                 // contexts run, in order
    bool hang = false;                           // ELSP writes load the context (idle-to-active event) and nothing runs
    uint32_t media_commands = 0;                 // MFX / MFD commands seen
  };

  // Assumption 9: the video codec engine's MFX and MFD commands (DW0 bits 31:27 = 0x0e) go to `media` with the engine index, the GGTT
  // address of DW0 and the length; false stops the element as a hang would. Without it they are counted and skipped.
  std::function<bool(uint32_t engine, uint64_t at, uint32_t dwords)> media;
  // Assumption 10: the render engine's batch commands, with the GGTT address of DW0 and the length.
  std::function<bool(uint64_t at, uint32_t dwords)> render;

  static constexpr uint32_t kMasterIrq = 0x44200, kGtIsr0 = 0x44300, kGdrst = 0x941c;
  static constexpr uint32_t kPcodeMailbox = 0x138124, kPcodeData = 0x138128, kRpStateCap = 0x145998, kRc6CtxInfo = 0x8504;
  static constexpr uint32_t kSidebandDoorbell = 0x182100, kSidebandData = 0x182104, kSidebandAddress = 0x182108;
  static constexpr uint32_t kDefaultCap = 0x16u | (0x0cu << 8) | (0x06u << 16);   // RP0 22, RP1 12, RPn 6

  explicit FakeIntelGen8Gpu(uint16_t device_id) : rig(device_id), pci(device_id), regs(rig.gt.regs) {
    cherryview = rig.info.platform == hardware::intel_gen8::Gen8Platform::Cherryview;
    // 4.1: GGTT entries 2 MiB (1 GiB of address space), 32 MiB stolen at 0x7b000000; Cherryview: GGMS bits 9:8, GMS bits 7:3.
    pci.set32(0x50, cherryview ? ((1u << 8) | (1u << 3)) : ((1u << 6) | (1u << 8)));
    pci.set32(0x5c, 0x7b000000u);
    if (cherryview) {
      regs.poke(0x182168, 1u << 10);   // CHV_FUSE_GT
    } else {
      regs.poke(0x9120, 1u << 25);     // GEN8_FUSE2: slice 0
    }
    regs.poke(kRpStateCap, kDefaultCap);
    regs.poke(kRc6CtxInfo, 1);
    define_interrupts();
    define_reset();
    define_pcode();
    define_sideband();
    for (uint32_t i = 0; i < hardware::intel_gen8::kGen8EngineCount; ++i) {
      const auto engine = static_cast<hardware::intel_gen8::Gen8Engine>(i);
      if (!hardware::intel_gen8::gen8_has_engine(rig.info, engine)) continue;
      const hardware::intel_gen8::Gen8EngineInfo& info = hardware::intel_gen8::gen8_engine_info(engine);
      auto model = std::make_unique<EngineModel>();
      model->base = info.base;
      model->bank = info.interrupt_bank;
      model->shift = info.interrupt_shift;
      model->index = i;
      define_engine(*model);
      engines[i] = std::move(model);
    }
  }

  EngineModel* engine(hardware::intel_gen8::Gen8Engine e) { return engines[static_cast<uint32_t>(e)].get(); }

  // Memory through the GGTT (assumption 4); false for an address that is not mapped.
  bool read32(uint64_t ggtt, uint32_t* value) const {
    const uint8_t* p = gtt.host(ggtt & ~uint64_t{3});
    if (!p) return false;
    *value = __atomic_load_n(reinterpret_cast<const uint32_t*>(p), __ATOMIC_ACQUIRE);
    return true;
  }
  bool write32(uint64_t ggtt, uint32_t value) {
    uint8_t* p = gtt.host(ggtt & ~uint64_t{3});
    if (!p) {
      violation("write to unmapped GGTT address " + hex(ggtt));
      return false;
    }
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);
    return true;
  }
  void violation(const std::string& text) {
    std::lock_guard<std::mutex> g(m_);
    violations.push_back(text);
  }
  std::vector<std::string> violations_copy() const {
    std::lock_guard<std::mutex> g(m_);
    return violations;
  }
  static std::string hex(uint64_t v) {
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(v));
    return buffer;
  }

  IntelGen8Rig rig;
  FakeIntelGen8Pci pci;
  RegisterModel& regs;
  FakeIntelGen8GttWindow gtt;
  bool cherryview = false;
  bool gdrst_stuck = false;
  bool pcode_answers = true;
  uint32_t rpe_reply = 0x0a00;
  uint32_t esr_at_enable[hardware::intel_gen8::kGen8EngineCount] = {};   // RING_ESR until the engine is reset
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> sideband;          // (port, register) -> value
  std::unique_ptr<EngineModel> engines[hardware::intel_gen8::kGen8EngineCount];
  uint32_t full_resets = 0, engine_resets = 0;
  std::vector<std::string> violations;

 private:
  static uint32_t lookup_slot(const uint32_t* state, uint32_t address) {
    for (uint32_t i = 0; i + 1 < 1024; ++i)
      if (state[i] == address) return i + 1;
    return 0;
  }

  // ---------------------------------------------------------------- interrupts (assumption 6)
  void define_interrupts() {
    for (uint32_t bank = 0; bank < 4; ++bank) regs.define(kGtIsr0 + 0x10 * bank + 8).write_one_to_clear();
    regs.define(0x444e8).write_one_to_clear();   // PCU IIR
    regs.define(0x1820a4).write_one_to_clear();  // VLV_IIR (Cherryview)
    regs.define(kMasterIrq).on_read([this](uint64_t v) -> uint64_t {
      uint64_t out = v & 0x80000000u;
      const uint32_t b0 = static_cast<uint32_t>(regs.peek(kGtIsr0 + 8)), b1 = static_cast<uint32_t>(regs.peek(kGtIsr0 + 0x18));
      const uint32_t b2 = static_cast<uint32_t>(regs.peek(kGtIsr0 + 0x28)), b3 = static_cast<uint32_t>(regs.peek(kGtIsr0 + 0x38));
      out |= (b0 & 0xFFFF) ? 1u : 0u;
      out |= (b0 >> 16) ? 2u : 0u;
      out |= (b1 & 0xFFFF) ? 4u : 0u;
      out |= (b1 >> 16) ? 8u : 0u;
      out |= b2 ? 0x10u : 0u;
      out |= (b3 & 0xFFFF) ? 0x40u : 0u;
      return out;
    });
  }
  void raise_event(EngineModel& e, uint32_t event_bits) {
    const uint32_t bank = kGtIsr0 + 0x10 * e.bank;
    const uint32_t bits = event_bits << e.shift;
    const uint32_t ier = static_cast<uint32_t>(regs.peek(bank + 0xc)), imr = static_cast<uint32_t>(regs.peek(bank + 4));
    const uint32_t ring_imr = static_cast<uint32_t>(regs.peek(e.base + 0xa8));
    const uint32_t latched = bits & ier & ~imr & ~ring_imr;
    if (latched) regs.poke_bits(bank + 8, latched);
  }

  // ---------------------------------------------------------------- reset (assumption 7)
  void define_reset() {
    regs.define(kGdrst).on_write([this](uint64_t v) {
      if (v & 1u) ++full_resets;
      else if (v) ++engine_resets;
      for (auto& e : engines) {
        if (!e) continue;
        const uint32_t bit = hardware::intel_gen8::gen8_engine_info(static_cast<hardware::intel_gen8::Gen8Engine>(e->index)).reset_bit;
        if ((v & 1u) || (v & bit)) {
          e->context_registers.clear();
          e->csb_write = 5;
        }
        if (v & bit) esr_at_enable[e->index] = 0;
      }
    });
    regs.define(kGdrst).on_read([this](uint64_t v) -> uint64_t { return gdrst_stuck ? v : 0; });
  }

  // ---------------------------------------------------------------- pcode (Broadwell) and sideband (Cherryview)
  void define_pcode() {
    regs.define(kPcodeMailbox).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0 || !pcode_answers) return;
      if ((v & 0xff) == 0x1a) {
        regs.poke(kPcodeData, rpe_reply);
        regs.poke(kPcodeMailbox, 0);
      } else {
        regs.poke(kPcodeMailbox, 1);   // an error code for anything else
      }
    });
  }
  void define_sideband() {
    // 15.2's Cherryview values: HPLL VCO 1600 MHz, CZ and GPLL dividers, RP0 by EU count, RPe, RPn, the GPLL enabled.
    sideband[{0x14, 0x08}] = 0x1;
    sideband[{0x14, 0x62}] = (0x0eu << 8) | 0x0eu;
    sideband[{0x14, 0x67}] = (0x0eu << 8) | 0x0eu;
    sideband[{0x04, 0x136}] = 0x201c1810;
    sideband[{0x04, 0xdf}] = 0x0e00;
    sideband[{0x04, 0x137}] = 0x0800;
    sideband[{0x04, 0xd8}] = 0x10;
    regs.define(kSidebandDoorbell).on_write([this](uint64_t v) {
      const uint32_t word = static_cast<uint32_t>(v);
      if ((word & 1u) == 0) return;
      const uint32_t opcode = (word >> 16) & 0xFF, port = (word >> 8) & 0xFF;
      const uint32_t address = static_cast<uint32_t>(regs.peek(kSidebandAddress));
      {
        std::lock_guard<std::mutex> g(m_);
        if (opcode == 0x06 || opcode == 0x00) regs.poke(kSidebandData, sideband[{port, address}]);
        else sideband[{port, address}] = static_cast<uint32_t>(regs.peek(kSidebandData));
        if (opcode == 0x07 && port == 0x04 && address == 0xd4) sideband[{0x04, 0xd8}] = (sideband[{0x04, 0xd4}] << 8) | 0x10;
      }
      regs.poke(kSidebandDoorbell, word & ~1u);
    });
  }

  // ---------------------------------------------------------------- the command streamer
  void define_engine(EngineModel& e) {
    const uint32_t base = e.base;
    // MI_MODE: STOP_RING (masked bit 8) sets MODE_IDLE (bit 9).
    regs.define(base + 0x9c).on_write([this, base](uint64_t v) {
      const uint32_t value = static_cast<uint32_t>(v);
      if ((value >> 16) & 0x100u) regs.poke_bits(base + 0x9c, (value & 0x100u) ? 0x200u : 0u, (value & 0x100u) ? 0u : 0x200u);
    });
    // RING_RESET_CTL: a request is answered with ready-for-reset at once.
    regs.define(base + 0xd0).on_write([this, base](uint64_t v) {
      const uint32_t value = static_cast<uint32_t>(v);
      if ((value >> 16) & 1u) regs.poke(base + 0xd0, (value & 1u) ? 0x3u : 0u);
    });
    regs.define(base + 0xb0).write_one_to_clear();   // EIR
    EngineModel* model = &e;
    regs.define(base + 0xb8).on_read([this, model](uint64_t) -> uint64_t { return esr_at_enable[model->index]; });
    regs.define(base + 0x3a0).on_write([model](uint64_t v) {
      const uint32_t value = static_cast<uint32_t>(v);
      if ((value >> 16) & 0x7u) model->csb_write = value & 0x7u;
    });
    regs.define(base + 0x230).on_write([this, model](uint64_t v) {
      model->elsp.push_back(static_cast<uint32_t>(v));
      if (model->elsp.size() < 4) return;
      const std::vector<uint32_t> d = model->elsp;
      model->elsp.clear();
      ++model->pairs;
      if (model->hang) {
        // The context is loaded (idle to active) and then never finishes.
        if (d[3] & 1u) {
          csb(*model, 0x1, 0);
          raise_event(*model, 1u << 8);
        }
        return;
      }
      run_pair(*model, d[3], d[2], d[1], d[0]);
    });
  }

  void csb(EngineModel& e, uint32_t low, uint32_t high) {
    const uint64_t hwsp = regs.peek(e.base + 0x80) & 0xFFFFF000u;
    e.csb_write = (e.csb_write + 1) % 6;
    (void)write32(hwsp + 4 * (0x10 + 2 * e.csb_write), low);
    (void)write32(hwsp + 4 * (0x11 + 2 * e.csb_write), high);
    (void)write32(hwsp + 4 * 0x1f, e.csb_write);
  }

  void run_pair(EngineModel& e, uint32_t lo0, uint32_t hi0, uint32_t lo1, uint32_t hi1) {
    if ((lo0 & 1u) == 0) {
      violation("ELSP element 0 not valid");
      return;
    }
    csb(e, 0x1, 0);   // idle to active
    const bool second = (lo1 & 1u) != 0;
    if (!run_context(e, lo0 & 0xFFFFF000u)) return;   // hung: no further event
    if (second) {
      csb(e, 0x4 | 0x10, hi0);   // element switch, the first completed
      if (!run_context(e, lo1 & 0xFFFFF000u)) return;
      csb(e, 0x8 | 0x10, hi1);
    } else {
      csb(e, 0x8 | 0x10, hi0);   // active to idle, completed
    }
    raise_event(e, 1u << 8);   // context switch
  }

  static constexpr std::pair<uint32_t, uint32_t> kOaSlots[8] = {{0x2360, 0x120}, {0xe458, 0x2ce}, {0xe558, 0x2d0}, {0xe658, 0x2d2},
                                                                 {0xe758, 0x2d4}, {0xe45c, 0x2d6}, {0xe55c, 0x2d8}, {0xe65c, 0x2da}};

  bool run_context(EngineModel& e, uint64_t lrca) {
    ++e.contexts_run;
    e.lrcas.push_back(lrca);
    uint32_t* state = reinterpret_cast<uint32_t*>(gtt.host(lrca + 4096));
    if (!state) {
      violation("LRCA not mapped " + hex(lrca));
      return false;
    }
    const uint32_t head_slot = lookup_slot(state, e.base + 0x34), tail_slot = lookup_slot(state, e.base + 0x30);
    const uint32_t start_slot = lookup_slot(state, e.base + 0x38), ctl_slot = lookup_slot(state, e.base + 0x3c);
    const uint32_t control_slot = lookup_slot(state, e.base + 0x244);
    if (!head_slot || !tail_slot || !start_slot || !ctl_slot || !control_slot) {
      violation("register state without ring registers at " + hex(lrca));
      return false;
    }
    const uint32_t control = state[control_slot];
    const bool inhibit = (control & 0x10001u) == 0x10001u;
    const bool render = e.index == 0;
    if (inhibit) {
      ++e.inhibited;
      e.context_registers.clear();
    } else {
      ++e.restored;
      if (render) {
        const uint32_t* saved = reinterpret_cast<const uint32_t*>(gtt.host(lrca + 2 * 4096));
        if (saved) {
          e.context_registers.clear();
          for (uint32_t i = 0; i < saved[0] && 2 + 2 * i < 1024; ++i) e.context_registers[saved[1 + 2 * i]] = saved[2 + 2 * i];
        }
        for (const auto& [address, dword] : kOaSlots)   // assumption 8
          if (state[dword] == address) e.context_registers[address] = state[dword + 1];
      }
    }
    const uint32_t start = state[start_slot] & 0xFFFFF000u;
    const uint32_t size = (state[ctl_slot] & 0x1FF000u) + 4096;
    uint32_t head = state[head_slot] & 0x1FFFFCu;
    const uint32_t tail = state[tail_slot] & 0x1FFFF8u;
    if (tail >= size || (state[ctl_slot] & 1u) == 0) {
      violation("bad ring in context " + hex(lrca));
      return false;
    }
    if (!run_ring(e, start, size, head, tail)) return false;
    state[head_slot] = tail;   // assumption 3
    if (render) {
      for (const auto& [address, dword] : kOaSlots) {   // assumption 8
        const auto found = e.context_registers.find(address);
        state[dword] = address;
        state[dword + 1] = found != e.context_registers.end() ? found->second : 0;
      }
      uint32_t* saved = reinterpret_cast<uint32_t*>(gtt.host(lrca + 2 * 4096));
      if (saved) {
        uint32_t n = 0;
        for (const auto& [address, value] : e.context_registers) {
          if (2 + 2 * n >= 1024) break;
          saved[1 + 2 * n] = address;
          saved[2 + 2 * n] = value;
          ++n;
        }
        saved[0] = n;
      }
    }
    return true;
  }

  static uint32_t length_of(uint32_t dw0) {
    const uint32_t type = dw0 >> 29;
    if (type == 0) {
      const uint32_t opcode = (dw0 >> 23) & 0x3F;
      if (opcode < 0x10) return 1u;
      return (dw0 & (opcode == 0x22 ? 0xFFu : 0x3Fu)) + 2u;   // MI lengths are bits 5:0 (LRI: 7:0); bits 6 and 7 are flags
    }
    if (type == 3 && ((dw0 >> 24) == 0x68 || (dw0 >> 24) == 0x69)) return 1;   // the single-dword commands: VF_STATISTICS, PIPELINE_SELECT
    return (dw0 & 0xFFu) + 2u;
  }

  // One command stream: the ring from head to tail, with calls into batches (assumption 4). False: the element hung or broke a rule.
  bool run_ring(EngineModel& e, uint64_t start, uint32_t size, uint32_t head, uint32_t tail) {
    const uint64_t hwsp = regs.peek(e.base + 0x80) & 0xFFFFF000u;
    uint32_t guard = 0;
    std::string trace = "start " + hex(head) + ":";
    while (head != tail) {
      uint32_t dw[8] = {};
      if (!read32(start + head, &dw[0])) {
        violation("ring not mapped");
        return false;
      }
      const uint32_t n = length_of(dw[0]);
      if (guard < 40) trace += " " + hex(dw[0]) + "/" + std::to_string(n);
      for (uint32_t i = 1; i < n && i < 8; ++i) (void)read32(start + (head + 4 * i) % size, &dw[i]);
      if ((dw[0] & 0xFF800000u) == 0x18800000u) {   // MI_BATCH_BUFFER_START from the ring
        if (dw[0] & (1u << 8)) {
          ++ppgtt_skipped;
        } else if (!run_batch(e, hwsp, dw[1] | (uint64_t{dw[2]} << 32))) {
          return false;
        }
      } else if (!execute(e, hwsp, dw, n, start + head)) {
        return false;
      }
      head = (head + 4 * n) % size;
      if (++guard > 100000) {
        violation("ring does not end: head " + hex(head) + " tail " + hex(tail) + " size " + hex(size) + " dw0 " + hex(dw[0]) + " " + trace);
        return false;
      }
    }
    return true;
  }

  bool run_batch(EngineModel& e, uint64_t hwsp, uint64_t address) {
    const bool outer = !in_batch_;
    in_batch_ = true;
    const bool ok = run_batch_body(e, hwsp, address);
    if (outer) in_batch_ = false;
    return ok;
  }
  bool in_batch_ = false;

  bool run_batch_body(EngineModel& e, uint64_t hwsp, uint64_t address) {
    e.batches.push_back(address);
    uint64_t at = address;
    for (uint32_t guard = 0; guard < 100000; ++guard) {
      uint32_t dw[8] = {};
      if (!read32(at, &dw[0])) {
        violation("batch not mapped at " + hex(at));
        return false;
      }
      const uint32_t n = length_of(dw[0]);
      for (uint32_t i = 1; i < n && i < 8; ++i) (void)read32(at + 4 * i, &dw[i]);
      if (dw[0] == 0x05000000u) return true;   // MI_BATCH_BUFFER_END
      if ((dw[0] & 0xFF800000u) == 0x18800000u) {
        if (dw[0] & (1u << 8)) {
          ++ppgtt_skipped;
          return true;
        }
        const uint64_t target = dw[1] | (uint64_t{dw[2]} << 32);
        if (dw[0] & (1u << 22)) {   // second level: a call
          if (!run_batch(e, hwsp, target)) return false;
        } else {                    // first level: a chain
          e.batches.push_back(target);
          at = target;
          continue;
        }
      } else if (!execute(e, hwsp, dw, n, at)) {
        return false;
      }
      at += 4 * n;
    }
    violation("batch does not end");
    return false;
  }

  bool execute(EngineModel& e, uint64_t hwsp, const uint32_t* dw, uint32_t n, uint64_t at) {
    const uint32_t type = dw[0] >> 29;
    if (e.index == 0 && render && in_batch_ && !render(at, n)) {
      violation("the 3D pipeline model refused a command");
      return false;
    }
    if (type == 0) {
      const uint32_t opcode = (dw[0] >> 23) & 0x3F;
      switch (opcode) {
        case 0x02: ++e.user_interrupts; raise_event(e, 1u); return true;   // MI_USER_INTERRUPT
        case 0x22: {                                                      // MI_LOAD_REGISTER_IMM
          for (uint32_t i = 1; i + 1 < n; i += 2) {
            uint32_t r = 0, v = 0;
            if (!read32(at + 4 * i, &r) || !read32(at + 4 * (i + 1), &v)) return false;
            load_register(e, r, v);
          }
          return true;
        }
        case 0x24: {                                                      // MI_STORE_REGISTER_MEM
          const auto found = e.context_registers.find(dw[1]);
          const uint32_t value = found != e.context_registers.end() ? found->second : static_cast<uint32_t>(regs.peek(dw[1]));
          (void)write32((dw[2] & ~3u) | (uint64_t{dw[3]} << 32), value);
          return true;
        }
        case 0x20: {                                                      // MI_STORE_DATA_IMM
          if ((dw[0] & (1u << 22)) == 0) {
            ++ppgtt_skipped;
            return true;
          }
          (void)write32((dw[1] & ~3u) | (uint64_t{dw[2]} << 32), dw[3]);
          return true;
        }
        case 0x26: {                                                      // MI_FLUSH_DW
          if (((dw[0] >> 14) & 3u) != 1u) return true;
          if (dw[0] & (1u << 21)) (void)write32(hwsp + (dw[1] & 0xFF8u), dw[3]);
          else if (dw[1] & 4u) (void)write32((dw[1] & ~7u) | (uint64_t{dw[2]} << 32), dw[3]);
          else ++ppgtt_skipped;
          return true;
        }
        case 0x1c: {                                                      // MI_SEMAPHORE_WAIT
          uint32_t value = 0;
          if (!read32((dw[2] & ~3u) | (uint64_t{dw[3]} << 32), &value)) return true;
          if (((dw[0] >> 12) & 7u) == 4u && value != dw[1]) {
            violation("semaphore wait blocks");
            return false;
          }
          return true;
        }
        default: return true;
      }
    }
    if ((dw[0] >> 27) == 0xEu) {   // MFX / MFD (type 3, pipeline 2): the media model, when a test gives one (assumption 9)
      ++e.media_commands;
      return media ? media(e.index, at, n) : true;
    }
    if (dw[0] == 0x7a000004u) {   // PIPE_CONTROL
      if (((dw[1] >> 14) & 3u) != 1u) return true;
      if (dw[1] & (1u << 21)) (void)write32(hwsp + (dw[2] & 0xFFCu), dw[4]);
      else if (dw[1] & (1u << 24)) (void)write32((dw[2] & ~3u) | (uint64_t{dw[3]} << 32), dw[4]);
      else ++ppgtt_skipped;
      return true;
    }
    if ((dw[0] >> 16) == 0x7b00) ++e.primitives;
    return true;
  }

  void load_register(EngineModel& e, uint32_t reg, uint32_t value) {
    uint32_t& r = e.context_registers[reg];
    const uint32_t mask = value >> 16;
    r = (r & ~mask) | (value & mask);
    ++lri_writes;
  }

 public:
  uint32_t ppgtt_skipped = 0;
  uint32_t lri_writes = 0;

 private:
  mutable std::mutex m_;
};

}  // namespace drivertest
