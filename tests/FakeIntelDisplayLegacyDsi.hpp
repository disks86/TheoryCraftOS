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

// A model of the Valleyview/Cherryview MIPI DSI controller (DisplayLegacy.md section 12.22 and 12.22.4) on the test rig's register model,
// with the DSI PLL in the CCK model and a panel on the link:
//
// - Generic FIFO: words written to MIPI_LP/HS_GEN_DATA collect until a write to MIPI_LP/HS_GEN_CTRL, which makes one packet (port, HS
//   or LP, the three header bytes, the payload: the word count's bytes of the collected words for a long type). A read request (types
//   0x04, 0x14, 0x24, 0x06) puts the panel's reply words in the data register and sets GEN_READ_DATA_AVAIL. MIPI_GEN_FIFO_STAT reads
//   all four FIFOs empty, or full (control and data) while `fifo_stuck_full` is set.
// - MIPI_INTR_STAT is write-one-to-clear; a write to MIPI_DPI_CONTROL sets SPL_PKT_SENT_INTERRUPT unless `special_stuck` is set.
// - CCK_REG_DSI_PLL_CONTROL: the lock bit follows DSI_PLL_VCO_EN unless `pll_never_locks` is set.
// - The panel answers DCS GET_CONTROL_DISPLAY (0x54) with `control_display` and GET_DISPLAY_BRIGHTNESS (0x52) with `brightness`.
// - Every packet is also put in the rig's event list as "pkt" so its order against special packets ("spl") can be checked.
//
// Assumptions: the controller takes a packet at once (the FIFOs never fill unless asked); AFE_LATCHOUT reads clear.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"

namespace intel_display_legacy_test {

struct DsiPacketRecord {
  uint8_t port = 0;
  bool hs = false;
  uint8_t header[3] = {0, 0, 0};
  std::vector<uint8_t> payload;
  uint8_t type() const { return header[0] & 0x3F; }
  uint8_t channel() const { return header[0] >> 6; }
};

class FakeDsiController {
 public:
  static constexpr uint32_t kBase = 0x180000;
  static uint32_t reg(uint8_t port, uint32_t offset) { return kBase + offset + (port ? 0x800u : 0u); }
  static uint32_t port_ctrl(uint8_t port) { return port ? 0x1E1700u : 0x1E1190u; }

  std::vector<DsiPacketRecord> packets;
  std::vector<std::string> events;     // "pkt <type>", "spl <command>", in order
  bool fifo_stuck_full = false;
  bool special_stuck = false;
  bool pll_never_locks = false;
  bool read_never_answers = false;
  uint8_t control_display = 0x00;
  uint16_t brightness = 0;

  explicit FakeDsiController(Rig& rig) : rig_(rig) {
    for (uint8_t port = 0; port < 2; ++port) {
      for (uint8_t hs = 0; hs < 2; ++hs) {
        rig_.mmio.define(reg(port, hs ? 0xB068 : 0xB064))
            .on_write([this, port](uint64_t v) { data_[port].push_back(static_cast<uint32_t>(v)); })
            .on_read([this, port](uint64_t) -> uint64_t {
              if (reply_[port].empty()) return 0;
              const uint32_t word = reply_[port].front();
              reply_[port].erase(reply_[port].begin());
              return word;
            });
        rig_.mmio.define(reg(port, hs ? 0xB070 : 0xB06C)).on_write([this, port, hs](uint64_t v) { control(port, hs != 0, static_cast<uint32_t>(v)); });
      }
      rig_.mmio.define(reg(port, 0xB074)).on_read([this](uint64_t) -> uint64_t {
        return fifo_stuck_full ? (0x1000000u | 0x10000u | 0x100u | 0x1u) : (0x4000000u | 0x40000u | 0x400u | 0x4u);
      });
      rig_.mmio.define(reg(port, 0xB004)).write_one_to_clear();
      rig_.mmio.define(reg(port, 0xB048)).on_write([this, port](uint64_t v) {
        events.push_back("spl " + std::to_string(v & 0x3F));
        if (!special_stuck) rig_.mmio.poke_bits(reg(port, 0xB004), 0x40000000u);
      });
    }
    rig_.boxes.on_iosf_write([this](uint8_t unit, uint32_t address, uint32_t value) {
      if (unit == 0x14 && address == 0x48) {
        const bool lock = (value & 0x80000000u) != 0 && !pll_never_locks;
        rig_.boxes.set_iosf(0x14, 0x48, lock ? (value | 1u) : (value & ~1u));
      }
    });
  }

 private:
  void control(uint8_t port, bool hs, uint32_t value) {
    DsiPacketRecord p;
    p.port = port;
    p.hs = hs;
    p.header[0] = static_cast<uint8_t>(value);
    p.header[1] = static_cast<uint8_t>(value >> 8);
    p.header[2] = static_cast<uint8_t>(value >> 16);
    const uint8_t type = p.type();
    if (type == 0x29 || type == 0x39) {
      const size_t count = p.header[1] | size_t{p.header[2]} << 8;
      for (size_t i = 0; i < count; ++i) {
        const size_t word = i / 4;
        p.payload.push_back(word < data_[port].size() ? static_cast<uint8_t>(data_[port][word] >> (8 * (i % 4))) : 0xEE);
      }
      data_[port].clear();
    }
    packets.push_back(p);
    events.push_back("pkt " + std::to_string(type));
    if ((type == 0x04 || type == 0x14 || type == 0x24 || type == 0x06) && !read_never_answers) {
      uint32_t word = 0;
      if (type == 0x06 && p.header[1] == 0x54) word = control_display;
      if (type == 0x06 && p.header[1] == 0x52) word = brightness > 0xFF ? (uint32_t{static_cast<uint8_t>(brightness >> 8)} | uint32_t{static_cast<uint8_t>(brightness)} << 8) : brightness;
      reply_[port].push_back(word);
      rig_.mmio.poke_bits(reg(port, 0xB004), 0x20000000u);
    }
  }

  Rig& rig_;
  std::vector<uint32_t> data_[2];
  std::vector<uint32_t> reply_[2];
};

}  // namespace intel_display_legacy_test
