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

// Host tests only: the version 11+ DSI transcoders on a register model, written from docs/Hardware/Intel/DisplaySkylakeAndLater.md
// 12.15.1 and the DSI register companion: the command FIFO credits (DSI_CMD_TXCTL), the header and payload FIFOs (every packet is
// recorded with its payload words), the write-one-to-clear interrupt identity, LP messages (a bus turn-around answers a DCS read
// with a short response; ULPS entry shows at once), link ready following TRANS_DDI_FUNC_CTL's enable, and TRANSCONF's state following
// its enable. `link_ready = false` makes the link never come ready.
//
// Plus a VBT of a DSI tablet panel (block 2 child on MIPI A, blocks 40-43 for panel type 1, block 52's MIPI configuration, block 53's
// sequences) for the device tests.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

struct FakeIntelDisplaySklDsi {
  struct Sent {
    uint8_t dsi;
    uint32_t header;
    std::vector<uint32_t> payload;
    uint8_t data_type() const { return uint8_t(header & 0x3F); }
  };
  RegisterModel& r;
  std::vector<Sent> sent;
  std::vector<uint32_t> pending[2];
  bool link_ready = true;
  uint32_t btas = 0;

  explicit FakeIntelDisplaySklDsi(RegisterModel& model) : r(model) {
    namespace dsireg = hardware::intel_display_skl::dsireg;
    for (uint8_t d = 0; d < 2; ++d) {
      const uint32_t s = 0x800u * d;
      r.define(0x6B0D0 + s).on_read([](uint64_t) { return uint64_t(16) << 8 | 64u; });
      r.define(0x6B104 + s).on_write([this, d](uint64_t v) { pending[d].push_back(uint32_t(v)); });
      r.define(0x6B100 + s).on_write([this, d](uint64_t v) {
        sent.push_back({d, uint32_t(v), pending[d]});
        pending[d].clear();
      });
      r.define(0x6B074 + s).write_one_to_clear();
      r.define(0x6B0D8 + s).on_write([this, d, s](uint64_t v) {
        uint64_t now = v;
        if (v & dsireg::kLpBtaRequest) {
          ++btas;
          now &= ~uint64_t(dsireg::kLpBtaRequest);
          // A one-byte short read response: the command byte inverted.
          uint8_t command = 0;
          for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->dsi == d) {
              command = uint8_t(it->header >> 8);
              break;
            }
          r.poke(0x6B0E0 + s, 0x21u | uint32_t(command ^ 0xFF) << 8);
          r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta);
        }
        if (v & dsireg::kLpEnterUlps) now |= dsireg::kLpInUlps;
        r.poke(0x6B0D8 + s, now);
      });
      const uint32_t func = 0x6B400 + s, conf = 0x7B008 + s;
      r.define(func).on_write([this, s](uint64_t v) {
        if ((v >> 31) && link_ready) r.poke_bits(0x6B030 + s, dsireg::kLinkReady);
        if (!(v >> 31)) r.poke_bits(0x6B030 + s, 0, dsireg::kLinkReady);
      });
      r.define(0x6B030 + s).on_write([this, s](uint64_t v) {
        const uint64_t ready = r.peek(0x6B030 + s) & dsireg::kLinkReady;
        r.poke(0x6B030 + s, (v & ~uint64_t(dsireg::kLinkReady)) | ready);
      });
      r.define(conf).on_write([this, conf](uint64_t v) {
        r.poke(conf, (v & ~uint64_t(hardware::intel_display_skl::kTransconfStateEnable)) |
                         ((v >> 31) ? hardware::intel_display_skl::kTransconfStateEnable : 0u));
      });
    }
  }
  // The data types sent on transcoder `d`, in order.
  std::vector<uint8_t> types(uint8_t d) const {
    std::vector<uint8_t> t;
    for (const Sent& s : sent)
      if (s.dsi == d) t.push_back(s.data_type());
    return t;
  }
  bool sent_type(uint8_t d, uint8_t type) const {
    for (const Sent& s : sent)
      if (s.dsi == d && s.data_type() == type) return true;
    return false;
  }
};

// ------------------------------------------------------------------ the VBT of a DSI panel

struct DsiVbtBlock {
  std::vector<uint8_t> d;
  DsiVbtBlock& put(size_t at, uint64_t v, int n) {
    if (d.size() < at + size_t(n)) d.resize(at + size_t(n), 0);
    for (int i = 0; i < n; ++i) d[at + size_t(i)] = i < 8 ? uint8_t(v >> (8 * i)) : 0;
    return *this;
  }
  DsiVbtBlock& u8(size_t at, uint64_t v) { return put(at, v, 1); }
  DsiVbtBlock& u16(size_t at, uint64_t v) { return put(at, v, 2); }
  DsiVbtBlock& u32(size_t at, uint64_t v) { return put(at, v, 4); }
  DsiVbtBlock& bytes(size_t at, const std::vector<uint8_t>& b) {
    if (d.size() < at + b.size()) d.resize(at + b.size(), 0);
    for (size_t i = 0; i < b.size(); ++i) d[at + i] = b[i];
    return *this;
  }
};

struct FakeDsiPanelOptions {
  uint8_t dvo = 21;              // MIPI A (23: MIPI C)
  bool command_mode = false;
  bool dual_link = false;
  bool dcs_backlight = false;    // block 43 control type 3
  bool pmic_element = false;     // a PMIC element in the power-on sequence (needs the family unit's panel bus)
  std::vector<uint8_t> dsc_block;   // block 56 data; empty: no DSC
  uint8_t dsc_index = 0;
  bool hdmi_b = false;           // an HDMI connector on port B (DDC pin 2) after the panel
};

// A 1920x1080 60 Hz DTD (148.5 MHz, hblank 280, hsync 88/44, vblank 45, vsync 4/5, both syncs positive).
inline std::vector<uint8_t> dsi_dtd_1080p() {
  DsiVbtBlock b;
  b.u16(0, 14850);
  b.u8(2, 1920 & 0xFF).u8(3, 280 & 0xFF).u8(4, ((1920 >> 8) << 4) | (280 >> 8));
  b.u8(5, 1080 & 0xFF).u8(6, 45).u8(7, ((1080 >> 8) << 4) | 0);
  b.u8(8, 88).u8(9, 44);
  b.u16(0x0A, (4u << 4) | 5u);
  b.u8(0x0C, 344 & 0xFF).u8(0x0D, 194).u8(0x0E, ((344 >> 8) << 4) | 0);
  b.u8(0x11, (1u << 6) | (1u << 5) | (1u << 7));
  return b.d;
}

inline std::vector<uint8_t> dsi_panel_vbt(const FakeDsiPanelOptions& o) {
  using namespace hardware::intel_display_skl;
  FakeVbt vbt;
  vbt.bdb_version = 240;
  FakeVbtChild child;
  child.type(0x1400).dvo(o.dvo);   // a MIPI child (8.6.4: the DVO code makes it DSI)
  if (!o.dsc_block.empty()) child.set_bits(0x0A, (1u << 1) | uint32_t(o.dsc_index) << 8);   // compression enable, structure index
  vbt.children.push_back(child);
  if (o.hdmi_b) vbt.children.push_back(FakeVbtChild().type(0x60D2).dvo(1).ddc(2));
  auto add = [&](uint8_t id, const std::vector<uint8_t>& data) { vbt.extra_blocks.push_back(FakeVbt::block(id, data)); };
  // Block 42 first, block 41 pointing into it: 16 panels of 46-byte fp timing, DTD,
  // PnP ID.
  // The BDB header, block 2 (header, 5 bytes, 44 per child), block 42's header.
  constexpr uint32_t kFp = 46, kStride = kFp + 18 + 10;
  const uint32_t kData = 22 + 3 + 5 + 44 * uint32_t(vbt.children.size()) + 3;
  DsiVbtBlock data;
  for (uint32_t i = 0; i < 16; ++i) {
    const size_t at = size_t(i) * kStride;
    data.u16(at, 1000 + i).u16(at + kFp - 2, 0xFFFF);
    data.bytes(at + kFp, dsi_dtd_1080p());
    data.u16(at + kFp + 18, 0x4D10).u16(at + kFp + 20, 0x1000 + i);
  }
  const size_t names = size_t(16) * kStride;   // the panel name table and the tail after it
  for (uint32_t i = 0; i < 16; ++i) data.u8(names + 13 * i, 'A' + i);
  data.u16(names + 0x132, 0);
  add(kBdbLfpData, data.d);
  DsiVbtBlock ptrs;
  ptrs.u8(0, 3);
  for (uint32_t i = 0; i < 16; ++i) {
    const size_t at = 1 + 9 * size_t(i);
    ptrs.u16(at, kData + kStride * i).u8(at + 2, kFp);
    ptrs.u16(at + 3, kData + kStride * i + kFp).u8(at + 5, 18);
    ptrs.u16(at + 6, kData + kStride * i + kFp + 18).u8(at + 8, 10);
  }
  ptrs.u16(0x91, kData + kStride * 16).u8(0x93, 13);
  add(kBdbLfpDataPointers, ptrs.d);
  DsiVbtBlock options;
  options.u8(0, 1).put(1, 0, 0x21);   // panel type 1
  add(kBdbLfpOptions, options.d);
  // Block 43: PWM entries; panel 1 controller 0, control type 0 (PWM) or 3 (DSI DCS).
  DsiVbtBlock light;
  light.u8(0, 6);
  for (uint32_t i = 0; i < 16; ++i) light.u8(1 + 6 * i, 2).u16(2 + 6 * i, 200);
  light.u8(0x71 + 1, o.dcs_backlight ? 3 : 0);
  light.put(0x80, 0, 1);
  add(kBdbLfpBacklight, light.d);
  // Block 52: panel type 1's MIPI configuration.
  DsiVbtBlock m;
  m.put(0, 0, 822);
  const size_t c = 122;
  const uint32_t video = o.command_mode ? 0u : 1u;   // non-burst with sync pulses
  m.u32(c + 2, (o.command_mode ? 1u << 5 : 0u) | video << 6 | 4u << 10);   // RGB888
  m.u16(c + 6, (o.dual_link ? 1u : 0u) | 3u << 2);                         // 4 lanes
  m.u8(c + 0x17, 1);                                                      // escape clock divider 1 (tLPX 100 ns)
  m.u32(c + 0x1A, 0x100000).u32(c + 0x1E, 0x200000).u32(c + 0x22, 0x10000).u32(c + 0x2A, 0x7D0);
  m.u8(c + 0x5D, 8).u8(c + 0x5E, 60).u16(c + 0x62, 300).u8(c + 0x67, 120).u8(c + 0x68, 70).u16(c + 0x69, 250);
  m.u16(0x2DC + 10, 50).u16(0x2DC + 12, 0).u16(0x2DC + 14, 0).u16(0x2DC + 16, 30).u16(0x2DC + 18, 500);
  add(kBdbMipiConfig, m.d);
  // Block 53 version 3 for panel type 1: power on {GPIO panel reset high (native 0), PMIC (optional)}, init OTP {DCS short write
  // 0x11 "exit sleep"}, display on {DCS short write 0x29}, display off {0x28}, power off {GPIO reset low}.
  auto sequence = [](uint8_t id, const std::vector<uint8_t>& elements) {
    DsiVbtBlock s;
    s.u8(0, id).u32(1, elements.size()).bytes(5, elements);
    return s.d;
  };
  std::vector<uint8_t> power_on = {3, 3, 0, 0, 0x01};   // GPIO: index 0, number 0 (panel reset), high
  if (o.pmic_element) {
    const std::vector<uint8_t> pmic = {6, 15, 0, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12, 1, 0, 0, 0, 0xFF, 0, 0, 0};
    power_on.insert(power_on.end(), pmic.begin(), pmic.end());
  }
  power_on.push_back(0);
  std::vector<uint8_t> all;
  for (const auto& s : {sequence(10, power_on), sequence(2, {1, 6, 0x00, 0x05, 2, 0, 0x11, 0x00, 0}),
                        sequence(3, {1, 6, 0x00, 0x05, 2, 0, 0x29, 0x00, 0}), sequence(4, {1, 6, 0x00, 0x05, 2, 0, 0x28, 0x00, 0}),
                        sequence(11, {3, 3, 0, 0, 0x00, 0})})
    all.insert(all.end(), s.begin(), s.end());
  all.push_back(0);
  DsiVbtBlock panels;
  panels.u8(0, 1).u32(1, all.size()).bytes(5, all);
  DsiVbtBlock block;
  block.u8(0, 3).u32(1, panels.d.size()).bytes(5, panels.d);
  std::vector<uint8_t> raw = {kBdbMipiSequence, uint8_t(block.d.size()), uint8_t(block.d.size() >> 8)};
  raw.insert(raw.end(), block.d.begin(), block.d.end());
  vbt.extra_blocks.push_back(raw);
  if (!o.dsc_block.empty()) add(kBdbCompressionParameters, o.dsc_block);
  return vbt.build();
}

}  // namespace drivertest
