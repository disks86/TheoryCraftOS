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

// Host tests only: a model of the NV04-style display's VGA ports (DisplayEvo.md 5.2, 6.1) on a RegisterModel, for the NvEvoNv04 tests.
//
// Per head: the CRTC index/data pair with a 256-entry file, the CR57/CR58 sub-file, the attribute index/data flip-flop (reset by an input
// status 1 read), the palette with its read and write indexes and the three-byte component counter, the pixel mask. The sequencer,
// graphics controller and misc output have one copy per head; before NV40 the shared PRMVIO ports reach the copy CR44 (owner, head 0's
// CRTC file) selects, from NV40 each head has its own ports (+0x2000).
//
// Behaviour taken from the document and checked here:
// - CR1F: 0x57 unlocks the head's extended registers, 0x99 (or any other value) locks them; writes to CR19 and above (except CR1F and
//   CR44) while locked are dropped and counted. CR1F reads 0x03 unlocked, 0x01 locked (a model choice; the document gives no read value).
// - NV11 mode: the first `owner_ignored_writes` CR44 writes do not take; a write takes only when CR2E is then written twice with the
//   same value (the quirk of 6.1).
// - Input status 1: bit 3 (vertical retrace) for the first `retrace_us` of every `frame_us`, bit 0 (display disabled) during the last
//   quarter of every `line_us`; both follow the fake clock. `retrace_stuck` / `blank_stuck` freeze them.
// - GeForce4-class mode (`check_retrace`): a CR53, CR54 or CR58-file write that is neither inside vertical retrace nor within
//   `after_retrace_us` of its end is recorded as a lockup (6.1 and 16 have the driver wait for the end of retrace, then write).
// - Input status 0 bit 4 is `sense()` of the palette entry 0 blue value, when a sense function is set.
// Every port write is also logged as text ("cr0.1f=57", "sr1.01=21", "ar0.10=01", "misc0=23", "gr0.05=40") into the EventLog.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <string>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace nvevotest {

class FakeNvEvoNv04 {
 public:
  struct Head {
    uint8_t cr_index = 0;
    uint8_t cr[256] = {};
    uint8_t cr58[16] = {};
    bool attr_data = false;   // the flip-flop: false = next write is the index
    uint8_t attr_index = 0;
    uint8_t ar[0x20] = {};
    uint8_t sr_index = 0, gr_index = 0;
    uint8_t sr[8] = {};
    uint8_t gr[16] = {};
    uint8_t misc = 0;
    uint8_t palette[768] = {};
    uint32_t pal_read = 0, pal_write = 0;   // byte positions
    bool locked = true;
  };

  FakeNvEvoNv04(drivertest::FakeDriverTime& time, bool nv40, drivertest::EventLog* log = nullptr)
      : time_(time), nv40_(nv40), log_(log), model_("bar0", 0x1000000, nullptr) {
    for (uint32_t h = 0; h < 2; ++h) attach_head(h);
    attach_vio(0);
    if (nv40_) attach_vio(1);
  }

  drivertest::RegisterModel& bar0() { return model_; }
  Head& head(uint32_t h) { return heads_[h & 1u]; }
  // The head the shared PRMVIO ports address (CR44 of head 0: 3 = head B).
  uint32_t owner_head() const { return heads_[0].cr[0x44] == 3 ? 1u : 0u; }

  uint64_t frame_us = 16667, retrace_us = 600, line_us = 64, after_retrace_us = 1000;
  bool retrace_stuck = false, retrace_stuck_value = false;
  bool blank_stuck = false;
  bool check_retrace = false;
  bool nv11 = false;
  uint32_t owner_ignored_writes = 0;
  uint32_t locked_writes_dropped = 0;
  uint32_t retrace_violations = 0;
  std::function<bool(uint8_t blue)> sense;

 private:
  void note(const char* what, uint32_t h, int index, uint8_t value) {
    if (!log_) return;
    char text[32];
    if (index < 0) snprintf(text, sizeof text, "%s%u=%02x", what, h, value);
    else snprintf(text, sizeof text, "%s%u.%02x=%02x", what, h, static_cast<unsigned>(index), value);
    log_->add(text);
  }
  bool in_retrace() const {
    if (retrace_stuck) return retrace_stuck_value;
    return time_.now_us() % frame_us < retrace_us;
  }
  bool near_retrace() const {
    if (retrace_stuck) return retrace_stuck_value;
    return time_.now_us() % frame_us < retrace_us + after_retrace_us;
  }
  bool blanking() const {
    if (blank_stuck) return false;
    return time_.now_us() % line_us >= line_us * 3 / 4;
  }

  void crtc_write(uint32_t h, uint8_t value) {
    Head& hd = heads_[h];
    const uint8_t i = hd.cr_index;
    note("cr", h, i, value);
    if (i == 0x1f) {
      hd.locked = value != 0x57;
      hd.cr[i] = value;
      return;
    }
    if (i >= 0x19 && i != 0x44 && hd.locked) {
      ++locked_writes_dropped;
      return;
    }
    if (check_retrace && (i == 0x53 || i == 0x54 || i == 0x58) && !near_retrace()) ++retrace_violations;
    if (i == 0x58) {
      hd.cr58[hd.cr[0x57] & 0xf] = value;
      return;
    }
    if (h == 0 && i == 0x44 && nv11) {
      pending_owner_ = value;
      dummy_writes_ = 0;
      if (owner_ignored_writes > 0) {
        --owner_ignored_writes;
        pending_owner_ = -1;
      }
      return;
    }
    if (h == 0 && i == 0x2e && nv11) {
      if (pending_owner_ >= 0 && value == pending_owner_ && ++dummy_writes_ == 2) {
        hd.cr[0x44] = static_cast<uint8_t>(pending_owner_);
        pending_owner_ = -1;
      }
      return;
    }
    hd.cr[i] = value;
  }
  uint8_t crtc_read(uint32_t h) {
    Head& hd = heads_[h];
    const uint8_t i = hd.cr_index;
    if (i == 0x1f) return hd.locked ? 0x01 : 0x03;
    if (i == 0x58) return hd.cr58[hd.cr[0x57] & 0xf];
    return hd.cr[i];
  }
  uint8_t status1(uint32_t h) {
    heads_[h].attr_data = false;
    return static_cast<uint8_t>((in_retrace() ? 0x08 : 0) | (blanking() ? 0x01 : 0));
  }
  void attr_write(uint32_t h, uint8_t value) {
    Head& hd = heads_[h];
    if (!hd.attr_data) {
      hd.attr_index = value;
      hd.attr_data = true;
      return;
    }
    note("ar", h, hd.attr_index & 0x1f, value);
    hd.ar[hd.attr_index & 0x1f] = value;
    hd.attr_data = false;
  }
  uint32_t vio_head(uint32_t port_head) const { return nv40_ ? port_head : owner_head(); }

  void attach_head(uint32_t h) {
    const uint64_t o = h * 0x2000;
    model_.define(0x6013d4 + o).width(1).on_write([this, h](uint64_t v) { heads_[h].cr_index = static_cast<uint8_t>(v); });
    model_.define(0x6013d5 + o).width(1).on_write([this, h](uint64_t v) { crtc_write(h, static_cast<uint8_t>(v)); }).on_read([this, h](uint64_t) {
      return crtc_read(h);
    });
    model_.define(0x6013da + o).width(1).on_read([this, h](uint64_t) { return status1(h); });
    model_.define(0x6013c2 + o).width(1).on_read([this, h](uint64_t) -> uint64_t {
      const uint8_t blue = heads_[h].palette[2];
      return sense && sense(blue) ? 0x10 : 0x00;
    });
    model_.define(0x6013c0 + o).width(1).on_write([this, h](uint64_t v) { attr_write(h, static_cast<uint8_t>(v)); });
    model_.define(0x6013c1 + o).width(1).on_read([this, h](uint64_t) { return heads_[h].ar[heads_[h].attr_index & 0x1f]; });
    model_.define(0x6813c6 + o).width(1);
    model_.define(0x6813c7 + o).width(1).on_write([this, h](uint64_t v) { heads_[h].pal_read = static_cast<uint32_t>(v & 0xff) * 3; });
    model_.define(0x6813c8 + o).width(1).on_write([this, h](uint64_t v) { heads_[h].pal_write = static_cast<uint32_t>(v & 0xff) * 3; });
    model_.define(0x6813c9 + o).width(1)
        .on_write([this, h](uint64_t v) {
          Head& hd = heads_[h];
          hd.palette[hd.pal_write % 768] = static_cast<uint8_t>(v);
          hd.pal_write = (hd.pal_write + 1) % 768;
        })
        .on_read([this, h](uint64_t) {
          Head& hd = heads_[h];
          const uint8_t v = hd.palette[hd.pal_read % 768];
          hd.pal_read = (hd.pal_read + 1) % 768;
          return v;
        });
  }
  void attach_vio(uint32_t port_head) {
    const uint64_t o = port_head * 0x2000;
    model_.define(0x0c03c4 + o).width(1).on_write([this, port_head](uint64_t v) { heads_[vio_head(port_head)].sr_index = static_cast<uint8_t>(v); });
    model_.define(0x0c03c5 + o).width(1)
        .on_write([this, port_head](uint64_t v) {
          const uint32_t h = vio_head(port_head);
          note("sr", h, heads_[h].sr_index & 7, static_cast<uint8_t>(v));
          heads_[h].sr[heads_[h].sr_index & 7] = static_cast<uint8_t>(v);
        })
        .on_read([this, port_head](uint64_t) {
          const uint32_t h = vio_head(port_head);
          return heads_[h].sr[heads_[h].sr_index & 7];
        });
    model_.define(0x0c03ce + o).width(1).on_write([this, port_head](uint64_t v) { heads_[vio_head(port_head)].gr_index = static_cast<uint8_t>(v); });
    model_.define(0x0c03cf + o).width(1)
        .on_write([this, port_head](uint64_t v) {
          const uint32_t h = vio_head(port_head);
          note("gr", h, heads_[h].gr_index & 0xf, static_cast<uint8_t>(v));
          heads_[h].gr[heads_[h].gr_index & 0xf] = static_cast<uint8_t>(v);
        })
        .on_read([this, port_head](uint64_t) {
          const uint32_t h = vio_head(port_head);
          return heads_[h].gr[heads_[h].gr_index & 0xf];
        });
    model_.define(0x0c03c2 + o).width(1).on_write([this, port_head](uint64_t v) {
      const uint32_t h = vio_head(port_head);
      note("misc", h, -1, static_cast<uint8_t>(v));
      heads_[h].misc = static_cast<uint8_t>(v);
    });
    model_.define(0x0c03cc + o).width(1).on_read([this, port_head](uint64_t) { return heads_[vio_head(port_head)].misc; });
  }

  drivertest::FakeDriverTime& time_;
  bool nv40_;
  drivertest::EventLog* log_;
  drivertest::RegisterModel model_;
  Head heads_[2];
  int pending_owner_ = -1;
  uint32_t dummy_writes_ = 0;
};

}  // namespace nvevotest
