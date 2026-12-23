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

// Host tests only: a model of an NVIDIA display engine in BAR0, written from docs/Hardware/Nvidia/DisplayEvo.md (sections 5 to 7 and 14), not
// from the driver. It models the VBIOS hand-over, the capability sources, the channel control state machines of EVO1, EVO2 and NVDisplay,
// the user areas (PUT, GET, PIO FREE), the BAR1 flush, and decodes every DMA channel's push buffer from GET to PUT when PUT moves, keeping
// the methods each channel received.
//
// Assumptions of this model (where the document leaves the hardware's behaviour open, the model takes the reading the drivers rely on):
//   A1. VBIOS hand-over: clearing bit 0 of the owner register clears its status bit 1 at once (unless `vbios_stuck`).
//   A2. EVO CHAN_CTRL: a write with bits 1:0 set starts the channel: bit 31 (busy) reads clear and the state bits 20:16 read 2 (DMA) at once,
//       unless the channel is in `stuck_channels`, whose bit 31 stays set (with state 2). Clearing bits 1:0 clears bits 20:16 (unless stuck). PIO: writing
//       0x2000 leaves bits 17:16 at 0; writing 1 sets bit 16; clearing bit 0 clears it.
//   A3. NVDisplay FE_CHNCTL: a write of bits 1:0 with bit 4 (DMA) or bit 0 alone (cursor) makes the channel idle: core state 0xb in 0x610630
//       bits 20:16, others 4 in 0x610664 + (ctrl-1)*4 bits 19:16. Clearing bit 1 (DMA) or bit 0 (cursor) deallocates it (state 0).
//   A4. A PUT write makes GET equal PUT at once (the engine consumed everything), unless `stall_get`; the methods between the old GET and
//       the new PUT are decoded and kept per user area (a decode failure is kept as `decode_errors`).
//   A5. BAR1 flush (0x070000): writing 1 completes at once (bit 1 reads 0) unless `flush_stuck`.
//   A6. PIO FREE (user area + 8) reads `pio_free` (default 0x3f).
//   A7. on_method, when set, sees each decoded method at the PUT write that passes it.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvEvoDisplay {
 public:
  struct Method {
    uint32_t method;
    uint32_t data;
  };

  explicit FakeNvEvoDisplay(const hardware::nv_evo::NvEvoChip& chip, EventLog* log = nullptr) : chip(chip), bar("bar0", 0x1000000, log), time(log) {
    bar.define(0x000).reset_value(uint64_t{chip.chipset} << 20).read_only();
    // BAR1 flush.
    bar.define(0x070000).on_write([this](uint64_t v) {
      if (v & 1) bar.poke(0x070000, flush_stuck ? 0x2 : 0x0);
    });
    define_ownership();
    define_channels();
  }

  // The VBIOS owns the display and asks for its release (7.2 to 7.4).
  void set_vbios_owned() {
    using hardware::nv_evo::NvEvoFamily;
    if (chip.family == NvEvoFamily::NvDisplay) {
      bar.poke(0x6254e8, 0x3);
    } else {
      bar.poke(0x6194e8, 0x3);
      bar.poke(chip.family == NvEvoFamily::Evo1 ? 0x610024 : 0x6100ac, 0x100);
    }
  }

  // The CPU view of a DMA channel's push buffer, so that PUT writes can be decoded.
  void attach_ring(uint32_t user_offset, ArrayView<const uint32_t> ring) { rings_[user_offset] = ring; }
  const std::vector<Method>& methods(uint32_t user_offset) { return methods_[user_offset]; }
  uint32_t method_value(uint32_t user_offset, uint32_t method, bool* found = nullptr) {
    uint32_t value = 0;
    bool seen = false;
    for (const Method& m : methods_[user_offset])
      if (m.method == method) value = m.data, seen = true;
    if (found) *found = seen;
    return value;
  }

  // Sets GET (the engine got that far).
  void set_get(uint32_t user_offset, uint32_t get) { bar.poke(user_offset + 4, get); }
  // A channel restarted at `put` (its saved PUT): decoding continues from there.
  void restart_at(uint32_t user_offset, uint32_t put) { last_put_[user_offset] = put, bar.poke(user_offset + 4, put); }
  // Marks a control index as one that never finishes starting or stopping (A2, A3).
  void stick_channel(uint32_t ctrl) { stuck_channels.insert(ctrl); }

  const hardware::nv_evo::NvEvoChip& chip;
  RegisterModel bar;
  FakeDriverTime time;
  bool vbios_stuck = false;
  bool flush_stuck = false;
  bool stall_get = false;
  uint32_t pio_free = 0x3f;
  std::set<uint32_t> stuck_channels;
  std::vector<std::string> decode_errors;
  // Called for every decoded method (user area, method, data), in push buffer order: a test's model of what a method makes the engine do
  // (A7: the engine acts on a method when PUT passes it).
  std::function<void(uint32_t, uint32_t, uint32_t)> on_method;

 private:
  void define_ownership() {
    const uint32_t owner = chip.family == hardware::nv_evo::NvEvoFamily::NvDisplay ? 0x6254e8 : 0x6194e8;
    bar.define(owner).on_write([this, owner](uint64_t v) {
      if (!(v & 1) && !vbios_stuck) bar.poke(owner, v & ~uint64_t{2});
    });
    if (chip.family == hardware::nv_evo::NvEvoFamily::Evo1) {
      bar.define(0x610020).write_one_to_clear();
      bar.define(0x610024).write_one_to_clear();
    } else if (chip.family == hardware::nv_evo::NvEvoFamily::Evo2) {
      bar.define(0x6100ac).write_one_to_clear();
      bar.define(0x61008c).write_one_to_clear();
      bar.define(0x61009c).write_one_to_clear();
    }
  }

  void define_channels() {
    using hardware::nv_evo::NvEvoFamily;
    if (chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2) {
      const uint32_t base = chip.family == NvEvoFamily::Evo1 ? 0x610200 : 0x610490;
      const uint32_t channels = chip.family == NvEvoFamily::Evo1 ? 9 : 17;
      for (uint32_t ctrl = 0; ctrl < channels; ++ctrl) {
        const uint32_t reg = base + ctrl * 0x10;
        bar.define(reg).on_write([this, reg, ctrl](uint64_t written) {
          uint32_t v = static_cast<uint32_t>(written);
          const bool stuck = stuck_channels.count(ctrl) != 0;
          if (v == 0x2000) {
            v &= ~0x30000u;                                   // PIO reset step
          } else if ((v & 0x3) == 0x3) {
            v = stuck ? (v | 0x80020000u) : ((v & ~0x80000000u & ~0x001f0000u) | 0x00020000u);   // DMA running (state 2)
          } else if ((v & 0x3) == 0x1 && !(v & 0x2000)) {
            if (!stuck) v = (v & ~0x30000u) | 0x10000u;        // PIO running
          } else if ((v & 0x3) == 0) {
            if (!stuck) v &= ~0x001f0000u;                     // stopped
          }
          bar.poke(reg, v);
        });
      }
      for (uint32_t user = 0; user < 21; ++user) define_user(0x640000 + user * 0x1000);
      return;
    }
    if (chip.family != NvEvoFamily::NvDisplay) return;
    for (uint32_t ctrl = 0; ctrl < 81; ++ctrl) {
      const uint32_t reg = 0x6104e0 + ctrl * 4;
      bar.define(reg).on_write([this, ctrl](uint64_t written) {
        const uint32_t v = static_cast<uint32_t>(written);
        const bool cursor = ctrl >= 73;
        const uint32_t state_reg = ctrl == 0 ? 0x610630u : 0x610664u + (ctrl - 1) * 4;
        const uint32_t idle = ctrl == 0 ? 0x000b0000u : 0x00040000u;
        if (stuck_channels.count(ctrl)) return;
        const bool allocated = cursor ? (v & 0x1) != 0 : (v & 0x3) == 0x3;
        const bool released = cursor ? (v & 0x1) == 0 : (v & 0x2) == 0;
        if (allocated) bar.poke(state_reg, idle);
        else if (released) bar.poke(state_reg, 0);
      });
    }
    define_user(0x680000);
    for (uint32_t user = 1; user < 81; ++user) define_user(0x690000 + (user - 1) * 0x1000);
  }

  void define_user(uint32_t area) {
    bar.define(area + 8).on_read([this](uint64_t) { return uint64_t{pio_free}; });
    bar.define(area + 0).on_write([this, area](uint64_t put) {
      const uint32_t get = last_put_[area];   // (decoded so far; GET itself may be stalled)
      last_put_[area] = static_cast<uint32_t>(put);
      const auto ring = rings_.find(area);
      if (ring != rings_.end() && get != put) {
        const hardware::nv_evo::NvEvoStatus status = hardware::nv_evo::nv_evo_decode_push(
            chip.push_format, ring->second, get, static_cast<uint32_t>(put), [&](uint32_t method, uint32_t data) {
              methods_[area].push_back({method, data});
              if (on_method) on_method(area, method, data);
            });
        if (status != hardware::nv_evo::NvEvoStatus::Ok) decode_errors.push_back(hardware::nv_evo::nv_evo_status_name(status));
      }
      if (!stall_get) bar.poke(area + 4, put);
    });
  }

  std::map<uint32_t, ArrayView<const uint32_t>> rings_;
  std::map<uint32_t, std::vector<Method>> methods_;
  std::map<uint32_t, uint32_t> last_put_;
};

}  // namespace drivertest
