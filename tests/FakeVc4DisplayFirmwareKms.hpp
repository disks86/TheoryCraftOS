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

// A pretend VideoCore firmware for the firmware-KMS tags (docs/Hardware/Broadcom/Vc4Display.FirmwareKms.md), written from the document: it walks
// the property message in place (section 8 of Vc4Display.md), answers the ten tags of section 2 from its own state, decodes SET_PLANE and SET_TIMING
// byte by byte from the section 4 layout (not with the unit's decoders), and records every tag in order as text.
//
// Assumptions of this model:
//  - FRAMEBUFFER_SET_DISPLAY_NUM selects the display for the FRAMEBUFFER_BLANK that follows in the same buffer only.
//  - GET_EDID_BLOCK_DISPLAY answers block number, display id, then the 128 bytes (the request's layout).
//  - Every answer sets the response length to the bytes it used; a refused tag fails the whole message (code 0x80000001).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/Platform/RaspberryPi/VcMailbox.hpp"

namespace drivertest {

struct FkmsDecodedPlane {
  uint32_t display, plane_id, image_type;
  int32_t layer;
  uint32_t width, height, pitch, vpitch, src_x, src_y, src_w, src_h;
  int32_t dst_x, dst_y;
  uint32_t dst_w, dst_h, alpha, num_planes, is_vu, color_encoding, planes[4], transform;
};

class FakeVc4FirmwareKms final : public hardware::IVcMailboxPort, public hardware::IVcMessageMemory {
 public:
  static constexpr uint32_t kBus = 0x3c000000;
  uint32_t words_[64] = {};

  // State.
  bool num_displays_fails = false;   // an old firmware: GET_NUM_DISPLAYS is refused
  uint32_t num_displays = 2;
  uint32_t ids[8] = {2, 7, 0, 3, 1, 4, 5, 6};
  bool id_fails = false;
  bool cfg_fails = false;
  uint32_t cfg[2] = {600000000, 340000000};
  uint32_t fixed_timing[9][9] = {};  // per display id: GET_DISPLAY_TIMING answer (9 words, display filled in by the firmware)
  uint8_t edid[9][2][128] = {};
  uint32_t edid_used_bytes = 136;
  bool power_fails = false, plane_fails = false, timing_fails = false;
  uint32_t power[9] = {};
  std::vector<std::string> tags;     // "blank 0 1", "power 2 1", "timing 7", "plane 2 0", "edid 2 1", ...
  std::vector<FkmsDecodedPlane> planes;
  std::vector<std::vector<uint8_t>> timings;   // the raw 36 bytes of each SET_TIMING

  ArrayView<uint32_t> words() override { return words_; }
  uint32_t bus_address() const override { return kBus; }

  bool send(uint32_t channel, uint32_t value) override {
    if (channel != hardware::kVcMailboxPropertyChannel || value != kBus) return false;
    answer();
    pending_ = true;
    return true;
  }
  bool receive(uint32_t channel, uint32_t* value) override {
    if (!pending_ || channel != hardware::kVcMailboxPropertyChannel) return false;
    pending_ = false;
    *value = kBus;
    return true;
  }

 private:
  uint8_t byte(uint32_t base, uint32_t offset) const { return static_cast<uint8_t>(words_[base + offset / 4] >> (8 * (offset % 4))); }
  uint32_t u16(uint32_t base, uint32_t offset) const { return byte(base, offset) | uint32_t(byte(base, offset + 1)) << 8; }
  uint32_t u32(uint32_t base, uint32_t offset) const { return u16(base, offset) | u16(base, offset + 2) << 16; }
  static int32_t s16(uint32_t v) { return static_cast<int16_t>(static_cast<uint16_t>(v)); }

  void answer() {
    bool ok = true;
    uint32_t at = 2;
    int32_t selected = -1;
    while (at + 3 <= 64 && words_[at] != 0) {
      const uint32_t id = words_[at], bytes = words_[at + 1];
      const uint32_t v = at + 3;
      uint32_t used = 0;
      bool tag_ok = true;
      switch (id) {
        case 0x00040013:
          if (num_displays_fails) tag_ok = false;
          words_[v] = num_displays;
          used = 4;
          break;
        case 0x00040016:
          if (id_fails || words_[v] >= 8) tag_ok = false;
          else words_[v] = ids[words_[v]];
          used = 4;
          break;
        case 0x00048013:
          selected = static_cast<int32_t>(words_[v]);
          used = 4;
          break;
        case 0x00040002:
          tags.push_back("blank " + std::to_string(selected) + " " + std::to_string(words_[v]));
          used = 4;
          break;
        case 0x00040018:
          if (cfg_fails) tag_ok = false;
          words_[v] = cfg[0];
          words_[v + 1] = cfg[1];
          used = 8;
          break;
        case 0x00040017: {
          const uint32_t display = byte(v, 0);
          tags.push_back("get_timing " + std::to_string(display));
          if (display >= 9 || bytes != 36) {
            tag_ok = false;
            break;
          }
          for (uint32_t i = 0; i < 9; ++i) words_[v + i] = fixed_timing[display][i];
          used = 36;
          break;
        }
        case 0x00048017: {
          tags.push_back("timing " + std::to_string(byte(v, 0)));
          std::vector<uint8_t> raw;
          for (uint32_t i = 0; i < 36; ++i) raw.push_back(byte(v, i));
          timings.push_back(raw);
          if (timing_fails || bytes != 36) tag_ok = false;
          break;
        }
        case 0x00048015: {
          FkmsDecodedPlane p;
          p.display = byte(v, 0);
          p.plane_id = byte(v, 1);
          p.image_type = byte(v, 2);
          p.layer = static_cast<int8_t>(byte(v, 3));
          p.width = u16(v, 4);
          p.height = u16(v, 6);
          p.pitch = u16(v, 8);
          p.vpitch = u16(v, 10);
          p.src_x = u32(v, 12);
          p.src_y = u32(v, 16);
          p.src_w = u32(v, 20);
          p.src_h = u32(v, 24);
          p.dst_x = s16(u16(v, 28));
          p.dst_y = s16(u16(v, 30));
          p.dst_w = u16(v, 32);
          p.dst_h = u16(v, 34);
          p.alpha = byte(v, 36);
          p.num_planes = byte(v, 37);
          p.is_vu = byte(v, 38);
          p.color_encoding = byte(v, 39);
          for (uint32_t i = 0; i < 4; ++i) p.planes[i] = u32(v, 40 + 4 * i);
          p.transform = u32(v, 56);
          planes.push_back(p);
          tags.push_back("plane " + std::to_string(p.display) + " " + std::to_string(p.plane_id));
          if (plane_fails || bytes != 60) tag_ok = false;
          break;
        }
        case 0x00048019:
          tags.push_back("power " + std::to_string(words_[v]) + " " + std::to_string(words_[v + 1]));
          if (power_fails || words_[v] >= 9) tag_ok = false;
          else power[words_[v]] = words_[v + 1];
          break;
        case 0x00030023: {
          const uint32_t block = words_[v], display = words_[v + 1];
          tags.push_back("edid " + std::to_string(display) + " " + std::to_string(block));
          if (display >= 9 || block >= 2 || bytes != 136) {
            tag_ok = false;
            break;
          }
          for (uint32_t i = 0; i < 32; ++i)
            words_[v + 2 + i] = uint32_t(edid[display][block][4 * i]) | uint32_t(edid[display][block][4 * i + 1]) << 8 |
                                uint32_t(edid[display][block][4 * i + 2]) << 16 | uint32_t(edid[display][block][4 * i + 3]) << 24;
          used = edid_used_bytes;
          break;
        }
        default:
          tags.push_back("unknown " + std::to_string(id));
          tag_ok = false;
      }
      ok = ok && tag_ok;
      words_[at + 2] = 0x80000000 | used;
      at += 3 + bytes / 4;
    }
    words_[1] = ok ? 0x80000000 : 0x80000001;
  }
  bool pending_ = false;
};

}  // namespace drivertest
