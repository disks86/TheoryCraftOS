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

// A model of NV50 PCOUNTER written from docs/Hardware/Nvidia/NV50Tesla.Pcounter.md alone (sections 2-5), for Nv50PcounterTest and the
// device tests. Each domain has 256 signals the test drives (signal()), and the model computes the trailer signals of section 3 itself
// (always 0, PERIODIC, the EVENT and FLAG of the other domains, taken from the previous cycle: the CONTINUOUS synchroniser). tick()
// runs one cycle of a domain: the four-input logic operations with their previous-cycle selections (3), the counter modes (4), the
// single-event state machine (5.1), the quad-event hidden counters and swaps (5.2), and record mode with packets written into a VM
// buffer the test maps (5.3). Writes to registers the chip does not have (SPEC_SRC and the record registers before G84, the high address
// byte before G92, USER_TRIGGER before GT215) are recorded as violations. The rest of BAR0 is plain storage.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pcounter.hpp"

namespace nv50test {

class FakeNv50Pcounter final : public hardware::driver::IRegisterSpace {
 public:
  struct Write {
    uint32_t offset, value;
  };

  explicit FakeNv50Pcounter(const hardware::nv_nv50::Nv50Chip& chip) : chip_(chip) {
    domains_ = hardware::nv_nv50::nv50_pcounter_domains(chip);
    for (uint32_t d = 0; d < domains_; ++d) {
      const auto base = hardware::nv_nv50::nv50_pcounter_trailer_base(chip, d);
      trailer_[d] = base.has_value() ? base.value() : 0xe0;
    }
  }

  // ---- Test controls ----
  void signal(uint32_t d, uint32_t n, bool level) { domain(d).input[n] = level; }
  void tick(uint32_t d, uint32_t cycles = 1) {
    for (uint32_t i = 0; i < cycles; ++i) step(d);
  }
  void set_dead(bool dead) { dead_ = dead; }
  // The record buffer as the GPU's VM sees it through channel `instance` and DMA object `dma`.
  void map_record_memory(uint64_t instance, uint32_t dma, uint64_t va, uint64_t bytes) {
    mem_instance_ = instance;
    mem_dma_ = dma;
    mem_va_ = va;
    memory_.assign(bytes, 0xcd);
  }
  const std::vector<uint8_t>& memory() const { return memory_; }
  const std::vector<Write>& writes() const { return log_; }
  void clear_log() { log_.clear(); }
  const std::vector<std::string>& violations() const { return violations_; }
  // A domain's state, for checks the registers do not show.
  uint32_t single_state(uint32_t d) const { return domains_state_[d].single; }
  bool flag(uint32_t d) const { return domains_state_[d].flag; }
  bool bound() const { return chan_valid_; }
  uint32_t bound_dma() const { return bound_dma_; }
  uint32_t bound_channel() const { return bound_chan_; }
  void force_quad_state(uint32_t d, uint32_t value) { domains_state_[d].quad = value; }
  uint32_t gctrl() const { return gctrl_; }

  // ---- IRegisterSpace ----
  uint64_t length() const override { return 0x1000000; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (dead_ || bytes != 4) return ~uint64_t{0} >> (64 - 8 * bytes);
    return read32_model(static_cast<uint32_t>(offset));
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (dead_) return;
    if (bytes != 4) {
      violations_.push_back("non-32-bit write");
      return;
    }
    log_.push_back({static_cast<uint32_t>(offset), static_cast<uint32_t>(value)});
    write32_model(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
  }

 private:
  struct Domain {
    bool input[256] = {};
    uint32_t src[4] = {};   // PRE, START, EVENT, STOP
    uint32_t op[6] = {};    // PRE, START, EVENT, STOP, SETFLAG, CLRFLAG
    uint32_t spec = 0, ctrl = 0, threshold = 0, init_pre = 0, init_stop = 0;
    uint32_t cycles = 0, cycles_alt = 0, event = 0, start = 0, pre = 0, stop = 0;
    uint32_t h_cycles = 0, h_alt = 0, h_event = 0, h_start = 0, h_pre = 0, h_stop = 0;
    uint32_t quad = 0, single = 0;
    bool flag = false, event_out = false;
    uint16_t prev = 0;   // the sixteen selected signals of the previous cycle (PRE 3:0, START 7:4, EVENT 11:8, STOP 15:12)
    uint64_t periodic_count = 0;
    // Record mode.
    uint32_t rec_high = 0, rec_limit = 0, rec_next = 0;
    bool rec_fault = false, rec_armed = false;
    uint64_t rec_cycles = 0;
    uint32_t rec_counter[12] = {};
    uint32_t rec_stop = 0;
  };

  static uint32_t sat_add(uint32_t a, uint32_t b) { return a > 0xffffffffu - b ? 0xffffffffu : a + b; }
  static bool truth(uint32_t op, bool a0, bool a1, bool a2, bool a3) {
    const uint32_t i = uint32_t{a0} | (uint32_t{a1} << 1) | (uint32_t{a2} << 2) | (uint32_t{a3} << 3);
    return ((op >> i) & 1) != 0;
  }
  bool g92() const { return chip_.chipset >= 0x92; }
  Domain& domain(uint32_t d) { return domains_state_[d < 8 ? d : 0]; }

  // The 256 signals of a domain now: the test's inputs with the trailer the model drives.
  void signals(uint32_t d, bool* out) {
    Domain& x = domain(d);
    memcpy(out, x.input, sizeof(x.input));
    const uint32_t base = trailer_[d];
    if (chip_.g84_or_later) {
      out[base + 0x0c] = false;
      const uint32_t n = (x.ctrl >> 21) & 7;
      out[base + 0x0d] = n != 0 && (gctrl_ & 0x10) == 0 && (x.periodic_count + 1) % (uint64_t{1} << (9 + n)) == 0;
    }
    for (uint32_t other = 0; other < domains_; ++other) {
      out[base + 0x10 + 7 - other] = domains_state_[other].event_out;
      out[base + 0x18 + 7 - other] = domains_state_[other].flag;
    }
  }

  void swap_quad(Domain& x) {
    x.cycles = x.h_cycles, x.cycles_alt = x.h_alt, x.event = x.h_event, x.start = x.h_start, x.pre = x.h_pre, x.stop = x.h_stop;
    x.h_cycles = x.h_alt = x.h_event = x.h_start = x.h_pre = x.h_stop = 0;
    x.quad = x.quad == 0 ? 1 : 3;
  }

  void write_packet(Domain& x, uint32_t stop_field) {
    const bool shrt = (x.ctrl & (1u << 20)) != 0;
    const uint32_t size = shrt ? 16 : 32;
    const uint64_t at = (uint64_t{x.rec_high} << 32) | x.rec_next;
    const bool target = chan_valid_ && bound_chan_ == (mem_instance_ >> 12) && bound_dma_ == mem_dma_;
    if (!target || at < mem_va_ || at + size > mem_va_ + memory_.size()) {
      x.rec_fault = true;   // a VM fault on the buffer: the domain is stuck (5.3 step 5)
      x.rec_armed = false;
      return;
    }
    uint8_t* p = memory_.data() + (at - mem_va_);
    auto put16 = [&p](uint32_t offset, uint32_t value) {
      p[offset] = static_cast<uint8_t>(value);
      p[offset + 1] = static_cast<uint8_t>(value >> 8);
    };
    put16(0, static_cast<uint32_t>(x.rec_cycles));
    put16(2, static_cast<uint32_t>(x.rec_cycles >> 16));
    put16(4, static_cast<uint32_t>(x.rec_cycles >> 32));
    put16(6, stop_field & 0xfff);
    for (uint32_t i = 0; i < (shrt ? 4u : 12u); ++i) put16(8 + 2 * i, x.rec_counter[i]);
    for (uint32_t& c : x.rec_counter) c = 0;
    x.rec_stop = 0;
    const bool last = x.rec_next >= x.rec_limit;
    x.rec_next += size;
    if (last) x.rec_armed = false;   // at or past RECORD_LIMIT: nothing more until RECORD_START
  }

  void step(uint32_t d) {
    Domain& x = domain(d);
    bool s[256];
    signals(d, s);
    bool sel[16];
    for (uint32_t k = 0; k < 16; ++k) sel[k] = s[(x.src[k / 4] >> (8 * (k % 4))) & 0xff];
    auto prev = [&x](uint32_t k) { return ((x.prev >> k) & 1) != 0; };
    // PRE and START: bits 16/17 delay arguments 0/1; bits 18/19 (G92) take source 0/1 of the previous cycle for arguments 2/3.
    auto four = [&](uint32_t op, uint32_t first) {
      const bool a0 = (op & (1u << 16)) ? prev(first) : sel[first];
      const bool a1 = (op & (1u << 17)) ? prev(first + 1) : sel[first + 1];
      const bool a2 = (op & (1u << 18)) ? prev(first) : sel[first + 2];
      const bool a3 = (op & (1u << 19)) ? prev(first + 1) : sel[first + 3];
      return truth(op, a0, a1, a2, a3);
    };
    const bool pre_in = four(x.op[0], 0);
    const bool start_in = four(x.op[1], 4);
    // SETFLAG: START_SRC[2], START_SRC[3], PRE_SRC[0], PRE_SRC[1]; CLRFLAG: PRE_SRC[2], PRE_SRC[3], START_SRC[0], START_SRC[1].
    auto flag_op = [&](uint32_t op, uint32_t i0, uint32_t i1, uint32_t i2, uint32_t i3) {
      const bool a0 = (op & (1u << 16)) ? prev(i0) : sel[i0];
      const bool a1 = (op & (1u << 17)) ? prev(i1) : sel[i1];
      const bool a2 = (op & (1u << 18)) ? prev(i0) : sel[i2];
      const bool a3 = (op & (1u << 19)) ? prev(i1) : sel[i3];
      return truth(op, a0, a1, a2, a3);
    };
    const bool setflag_in = flag_op(x.op[4], 6, 7, 0, 1);
    const bool clrflag_in = flag_op(x.op[5], 2, 3, 4, 5);
    // EVENT and STOP: bit 18 argument 3 = SETFLAG now; 19 (G92) argument 2 = source 0 previous; 20 (G92) argument 3 = source 1 previous.
    auto es = [&](uint32_t op, uint32_t first) {
      const bool a0 = (op & (1u << 16)) ? prev(first) : sel[first];
      const bool a1 = (op & (1u << 17)) ? prev(first + 1) : sel[first + 1];
      const bool a2 = (op & (1u << 19)) ? prev(first) : sel[first + 2];
      const bool a3 = (op & (1u << 18)) ? setflag_in : (op & (1u << 20)) ? prev(first + 1) : sel[first + 3];
      return truth(op, a0, a1, a2, a3);
    };
    const bool event_in = es(x.op[2], 8);
    const bool stop_in = es(x.op[3], 12);
    const uint32_t b4 = uint32_t{sel[4]} | (uint32_t{sel[5]} << 1) | (uint32_t{sel[6]} << 2) | (uint32_t{sel[7]} << 3);
    const uint32_t b6 = b4 | (uint32_t{sel[10]} << 4) | (uint32_t{sel[11]} << 5);
    const uint32_t b2 = uint32_t{sel[8]} | (uint32_t{sel[9]} << 1);
    const uint32_t counter_mode = (x.ctrl >> 4) & 7;
    uint32_t event_add = 0, extra_add = 0;
    switch (counter_mode) {
      case 0: event_add = event_in; break;
      case 1: event_add = event_in ? b4 : 0; break;
      case 2: event_add = event_in ? b6 : 0; break;
      case 3: event_add = event_in, extra_add = b4; break;
      case 4: event_add = b2, extra_add = b6; break;
      default: break;
    }
    const uint32_t mode = x.ctrl & 3;
    if (mode == 0) {
      switch (x.single) {
        case 1:   // WAIT_PRE
          if (pre_in) {
            if (x.pre == 0) x.single = 2;
            else --x.pre;
          }
          break;
        case 2:   // WAIT_START
          if (start_in) {
            x.cycles = x.cycles_alt = 0;
            if ((x.ctrl & (1u << 8)) == 0) x.event = 0;
            x.single = 3;
          }
          break;
        case 3:   // COUNTING
          x.cycles = sat_add(x.cycles, 1);
          x.cycles_alt = sat_add(x.cycles_alt, 1);
          x.event = sat_add(x.event, event_add);
          if (counter_mode >= 3) x.pre = sat_add(x.pre, extra_add);
          if (stop_in) {
            if (x.event >= x.threshold) x.start = sat_add(x.start, 1);
            if (x.stop != 0) {
              --x.stop;
              x.single = 2;
            } else {
              x.single = 0;
            }
          }
          break;
        default: break;
      }
      if (x.single != 0) {
        if (clrflag_in) x.flag = false;
        else if (setflag_in) x.flag = true;
      }
    } else if (mode == 1) {
      if (chip_.g84_or_later && s[x.spec & 0xff]) swap_quad(x);   // events of the swap cycle count in the new period
      x.h_cycles = sat_add(x.h_cycles, 1);
      x.h_alt = sat_add(x.h_alt, 1);
      x.h_event = sat_add(x.h_event, event_add);
      x.h_start = sat_add(x.h_start, counter_mode >= 3 ? extra_add : uint32_t{start_in});
      x.h_pre = sat_add(x.h_pre, pre_in);
      x.h_stop = sat_add(x.h_stop, stop_in);
      if (clrflag_in) x.flag = false;
      else if (setflag_in) x.flag = true;
    } else if (mode == 2) {
      if ((gctrl_ & 1) != 0) {
        x.rec_cycles = 0;
        for (uint32_t& c : x.rec_counter) c = 0;
        x.rec_stop = 0;
      } else if (x.rec_armed && !x.rec_fault) {
        x.rec_cycles = (x.rec_cycles + 1) & 0xffffffffffffull;
        bool full = false;
        for (uint32_t i = 0; i < 12; ++i) {
          if (sel[i] && x.rec_counter[i] < 0xffff) ++x.rec_counter[i];
          full |= x.rec_counter[i] >= 0xf000;
        }
        if (stop_in && x.rec_stop < 0xfff) ++x.rec_stop;
        if (stop_in) write_packet(x, x.rec_stop);
        else if (full) write_packet(x, 0);
      }
    }
    x.event_out = event_in;
    uint16_t now = 0;
    for (uint32_t k = 0; k < 16; ++k) now |= static_cast<uint16_t>(uint32_t{sel[k]} << k);
    x.prev = now;
    ++x.periodic_count;
  }

  bool per_domain(uint32_t offset, uint32_t base, uint32_t* d) const {
    if (offset < base || offset >= base + 0x20 || (offset & 3) != 0) return false;
    *d = (offset - base) / 4;
    return *d < 8;
  }

  uint32_t read32_model(uint32_t offset) {
    using namespace hardware::nv_nv50;
    uint32_t d = 0;
    if (offset >= kPcSigStatus && offset < kPcSigStatus + 0x100) {
      d = (offset - kPcSigStatus) / 0x20;
      const uint32_t word = ((offset - kPcSigStatus) % 0x20) / 4;
      if (d >= domains_) return 0;
      bool s[256];
      signals(d, s);
      uint32_t value = 0;
      for (uint32_t b = 0; b < 32; ++b) value |= uint32_t{s[word * 32 + b]} << b;
      return value;
    }
    if (per_domain(offset, kPcCtrl, &d)) {
      const Domain& x = domains_state_[d];
      return x.ctrl | (x.quad << 24) | (x.single << 28);
    }
    if (per_domain(offset, kPcSrcStatus, &d)) {
      const Domain& x = domains_state_[d];
      uint32_t v = 0;
      for (uint32_t k = 0; k < 16; ++k) v |= uint32_t{x.input[(x.src[k / 4] >> (8 * (k % 4))) & 0xff]} << k;
      return v;
    }
    if (per_domain(offset, kPcCtrCycles, &d)) return domains_state_[d].cycles;
    if (per_domain(offset, kPcCtrCyclesAlt, &d)) return domains_state_[d].cycles_alt;
    if (per_domain(offset, kPcCtrEvent, &d)) return domains_state_[d].event;
    if (per_domain(offset, kPcCtrStart, &d)) return domains_state_[d].start;
    if (per_domain(offset, kPcCtrPre, &d)) return domains_state_[d].pre;
    if (per_domain(offset, kPcCtrStop, &d)) return domains_state_[d].stop;
    if (per_domain(offset, kPcRecordStatus, &d)) {
      const Domain& x = domains_state_[d];
      return (x.rec_next & 0xfffffff0u) | (x.rec_fault ? 1u : 0u);
    }
    auto it = plain_.find(offset);
    return it == plain_.end() ? 0 : it->second;
  }

  void stop_single(Domain& x) { x.single = 0; }

  void write32_model(uint32_t offset, uint32_t value) {
    using namespace hardware::nv_nv50;
    uint32_t d = 0;
    const bool g84 = chip_.g84_or_later;
    auto need = [&](bool present, const char* what) {
      if (!present) violations_.push_back(std::string("write to ") + what + " on a chip without it");
    };
    const uint32_t src_bases[4] = {kPcPreSrc, kPcStartSrc, kPcEventSrc, kPcStopSrc};
    const uint32_t op_bases[6] = {kPcPreOp, kPcStartOp, kPcEventOp, kPcStopOp, kPcSetflagOp, kPcClrflagOp};
    for (uint32_t i = 0; i < 4; ++i) {
      if (per_domain(offset, src_bases[i], &d)) {
        need(d < domains_, "a missing domain");
        domains_state_[d].src[i] = value;
        stop_single(domains_state_[d]);
        return;
      }
    }
    for (uint32_t i = 0; i < 6; ++i) {
      if (!per_domain(offset, op_bases[i], &d)) continue;
      need(d < domains_, "a missing domain");
      Domain& x = domains_state_[d];
      x.op[i] = value;
      if (i != 0) {
        stop_single(x);
        return;
      }
      const uint32_t mode = x.ctrl & 3;
      if (mode == 0 && x.single == 0) {
        x.event = x.start = x.cycles = x.cycles_alt = 0;
        x.pre = x.init_pre;
        x.stop = x.init_stop;
        x.flag = false;
        x.single = 1;
      } else if (mode == 1) {
        swap_quad(x);
      }
      return;
    }
    if (per_domain(offset, kPcSpecSrc, &d)) {
      need(g84, "SPEC_SRC");
      domains_state_[d].spec = value;
      return;
    }
    if (per_domain(offset, kPcUserTrigger, &d)) {
      need(chip_.gt215_family, "USER_TRIGGER");
      user_[d] = value;
      return;
    }
    if (per_domain(offset, kPcThreshold, &d)) {
      domains_state_[d].threshold = value;
      return;
    }
    if (per_domain(offset, kPcCtrPre, &d)) {
      domains_state_[d].init_pre = value;
      return;
    }
    if (per_domain(offset, kPcCtrStop, &d)) {
      domains_state_[d].init_stop = value;
      return;
    }
    if (per_domain(offset, kPcCtrl, &d)) {
      need(d < domains_, "a missing domain");
      Domain& x = domains_state_[d];
      if ((value & 3) == 2) need(g84, "record mode");
      if ((value & (1u << 27)) != 0) x.rec_fault = false;   // FAULT_CLEAR: the bit only; the domain stays stuck
      x.ctrl = value & ~((3u << 24) | (1u << 27) | (3u << 28));
      return;
    }
    if (per_domain(offset, kPcQuadAck, &d)) {
      Domain& x = domains_state_[d];
      if ((value & 1) != 0) x.quad = x.quad == 3 ? 1 : 0;
      return;
    }
    if (per_domain(offset, kPcRecordAddressHigh, &d)) {
      need(g92(), "RECORD_ADDRESS_HIGH");
      domains_state_[d].rec_high = value & 0xff;
      return;
    }
    if (per_domain(offset, kPcRecordLimit, &d)) {
      need(g84, "RECORD_LIMIT");
      domains_state_[d].rec_limit = value & 0xfffffff0u;
      return;
    }
    if (per_domain(offset, kPcRecordStart, &d)) {
      need(g84, "RECORD_START");
      Domain& x = domains_state_[d];
      if ((x.ctrl & 3) != 2) violations_.push_back("RECORD_START written outside record mode");
      x.rec_next = value & 0xfffffff0u;
      x.rec_cycles = 0;
      for (uint32_t& c : x.rec_counter) c = 0;
      x.rec_stop = 0;
      x.rec_armed = true;
      return;
    }
    if (offset == kPcRecordDma) {
      need(g84, "RECORD_DMA");
      pending_dma_ = value & 0xffff;
      return;
    }
    if (offset == kPcRecordChan) {
      need(g84, "RECORD_CHAN");
      chan_valid_ = (value & (1u << 31)) != 0;
      bound_chan_ = value & 0x3fffffff;
      bound_dma_ = chan_valid_ ? pending_dma_ : 0;
      return;
    }
    if (offset == kPcGctrl) {
      need(g84, "GCTRL");
      gctrl_ = value;
      return;
    }
    plain_[offset] = value;
  }

  hardware::nv_nv50::Nv50Chip chip_;
  uint32_t domains_ = 0;
  uint32_t trailer_[8] = {};
  Domain domains_state_[8];
  uint32_t user_[8] = {};
  bool dead_ = false;
  bool chan_valid_ = false;
  uint32_t bound_chan_ = 0, bound_dma_ = 0, pending_dma_ = 0, gctrl_ = 0;
  uint64_t mem_instance_ = 0, mem_va_ = 0;
  uint32_t mem_dma_ = 0;
  std::vector<uint8_t> memory_;
  std::vector<Write> log_;
  std::vector<std::string> violations_;
  std::map<uint32_t, uint32_t> plain_;
};

}  // namespace nv50test
