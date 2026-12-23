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

// Host tests only: a model of one VC4/VC5/VC6 HDMI controller and of what hangs on its DDC bus, for Vc4DisplayHdmiTest.
//
// Assumptions of this model (each from docs/Hardware/Broadcom/Vc4Display.md; none checked on hardware):
// - The register blocks have the sizes of the section 4 table (BCM2835 `hdmi` 0x600 / `hd` 0x100; BCM2711 and BCM2712 `hdmi` 0x300, `dvp` 0x200,
//   `phy` 0x80 (BCM2712 0x300), `rm` 0x80, `packet` 0x200, `csc` 0x80, `cec` 0x100, `hd` 0x100). Registers live where the placement table puts them.
// - HDMI_RAM_PACKET_STATUS bit n follows HDMI_RAM_PACKET_CONFIG bit n at once (`packet_status_follows`; false: the status never moves).
// - HDMI_SCHEDULER_CONTROL.HDMI_ACTIVE follows MODE_HDMI at once (`active_follows`).
// - HDMI_FIFO_CTL.RECENTER_DONE is set by a write with RECENTER set and cleared by one without (`recenter_works`).
// - HDMI_HOTPLUG bit 0 is the connection state (`connected`).
// - The DDC bus carries the EDID at 0x50 with the segment pointer at 0x30 (E-DDC) and the SCDC at 0x54 (register offset write, then data): a write of
//   offset + bytes stores them, a read returns from the last offset. TMDS_Config is 0x20 and Scrambler_Status 0x21. Scrambler_Status bit 0 goes to 1
//   when `scrambler_locks` and TMDS_Config bit 0 is set.
#pragma once
#include <stdint.h>
#include <memory>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using hardware::vc4_display::HdmiBlock;
using hardware::vc4_display::HdmiRegister;
using hardware::vc4_display::HdmiVariant;

class FakeVc4DisplayDdc final : public hardware::II2cBus {
 public:
  explicit FakeVc4DisplayDdc(EventLog* log = nullptr) : log_(log) { scdc.assign(256, 0); }
  std::vector<uint8_t> edid;     // empty: no EDID answers
  std::vector<uint8_t> scdc;     // 256 SCDC registers
  bool present = true;           // false: nothing answers (no sink)
  bool scdc_present = true;
  bool scrambler_locks = true;
  uint32_t transfers = 0;

  bool transfer(ArrayView<Message> messages) override {
    ++transfers;
    if (!present) return false;
    for (const Message& m : messages) {
      if (m.address == hardware::i2c_edid::kSegmentAddress) {
        if (m.read || m.data.size() != 1) return false;
        segment_ = m.data[0];
      } else if (m.address == hardware::i2c_edid::kEdidAddress) {
        if (edid.empty()) return false;
        if (!m.read) {
          if (m.data.size() != 1) return false;
          edid_offset_ = m.data[0];
        } else {
          for (uint64_t i = 0; i < m.data.size(); ++i) {
            const uint64_t at = uint64_t{segment_} * 256 + edid_offset_ + i;
            m.data[i] = at < edid.size() ? edid[at] : 0xff;
          }
          segment_ = 0;
        }
      } else if (m.address == 0x54) {
        if (!scdc_present) return false;
        if (!m.read) {
          if (m.data.empty()) return false;
          scdc_offset_ = m.data[0];
          for (uint64_t i = 1; i < m.data.size(); ++i) {
            scdc[(scdc_offset_ + i - 1) & 0xff] = m.data[i];
            if (log_) log_->add("scdc w " + hex((scdc_offset_ + i - 1) & 0xff) + " " + hex(m.data[i]));
          }
          if (scrambler_locks && (scdc[0x20] & 1)) scdc[0x21] |= 1;
          if (!(scdc[0x20] & 1)) scdc[0x21] &= ~1;
        } else {
          for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = scdc[(scdc_offset_ + i) & 0xff];
        }
      } else {
        return false;
      }
    }
    return true;
  }

 private:
  EventLog* log_;
  uint8_t segment_ = 0, edid_offset_ = 0, scdc_offset_ = 0;
};

class FakeVc4DisplayHdmi {
 public:
  FakeVc4DisplayHdmi(HdmiVariant variant, EventLog* log = nullptr, RegisterModel* shared_hd = nullptr) : regs(variant), variant_(variant) {
    const bool bcm2835 = variant == HdmiVariant::Bcm2835;
    const bool bcm2712 = variant == HdmiVariant::Bcm2712Hdmi0 || variant == HdmiVariant::Bcm2712Hdmi1;
    const uint32_t used = hardware::vc4_display::hdmi_blocks_used(variant);
    for (uint32_t b = 1; b < hardware::vc4_display::reg::kHdmiBlockCount; ++b) {
      if (!(used & (1u << b))) continue;
      const HdmiBlock block = static_cast<HdmiBlock>(b);
      if (block == HdmiBlock::Hd && shared_hd) {
        regs.attach(block, *shared_hd);
        continue;
      }
      const std::string name(hardware::vc4_display::hdmi_block_name(block).data(), hardware::vc4_display::hdmi_block_name(block).size());
      blocks_[b] = std::make_unique<RegisterModel>(name, size_of(block, bcm2835, bcm2712), log);
      regs.attach(block, *blocks_[b]);
    }
    // Behaviour.
    define(HdmiRegister::RamPacketConfig).on_write([this](uint64_t v) {
      if (packet_status_follows) poke(HdmiRegister::RamPacketStatus, v & 0xffff);
    });
    define(HdmiRegister::SchedulerControl).on_write([this](uint64_t v) {
      if (!active_follows) return;
      const uint64_t active = (v & 1) ? 2 : 0;
      poke(HdmiRegister::SchedulerControl, (v & ~uint64_t{2}) | active);
    });
    define(HdmiRegister::FifoCtl).on_write([this](uint64_t v) {
      if (!recenter_works) return;
      constexpr uint64_t kRecenter = 1u << 6, kDone = 1u << 14;
      poke(HdmiRegister::FifoCtl, (v & kRecenter) ? (v | kDone) : (v & ~kDone));
    });
    define(HdmiRegister::Hotplug).on_read([this](uint64_t v) { return connected ? (v | 1) : (v & ~uint64_t{1}); });
  }

  hardware::vc4_display::HdmiRegs regs;
  bool packet_status_follows = true;
  bool active_follows = true;
  bool recenter_works = true;
  bool connected = true;

  RegisterModel& block(HdmiBlock block) { return *blocks_[static_cast<uint32_t>(block)]; }
  bool has_block(HdmiBlock block) const { return blocks_[static_cast<uint32_t>(block)] != nullptr; }
  RegisterModel& model_of(HdmiRegister r) { return block(hardware::vc4_display::reg::kHdmiPlacement[index()][static_cast<uint32_t>(r)].block); }
  uint32_t offset(HdmiRegister r) const { return hardware::vc4_display::reg::kHdmiPlacement[index()][static_cast<uint32_t>(r)].offset; }
  RegisterModel::Register& define(HdmiRegister r) { return model_of(r).define(offset(r)); }
  uint64_t peek(HdmiRegister r) { return model_of(r).peek(offset(r)); }
  void poke(HdmiRegister r, uint64_t v) { model_of(r).poke(offset(r), v); }
  std::vector<uint64_t> writes_to(HdmiRegister r) { return model_of(r).writes_to(offset(r)); }
  void clear_logs() {
    for (auto& b : blocks_)
      if (b) b->clear_log();
  }
  bool clean() const {
    for (const auto& b : blocks_)
      if (b && !b->violations().empty()) return false;
    return true;
  }
  // The words of a packet RAM slot.
  std::vector<uint32_t> slot(uint32_t id) {
    std::vector<uint32_t> words;
    RegisterModel& ram = model_of(HdmiRegister::RamPacketStart);
    for (uint32_t i = 0; i < 9; ++i) words.push_back(static_cast<uint32_t>(ram.peek(offset(HdmiRegister::RamPacketStart) + id * 0x24 + i * 4)));
    return words;
  }

 private:
  uint32_t index() const { return static_cast<uint32_t>(variant_); }
  static uint64_t size_of(HdmiBlock block, bool bcm2835, bool bcm2712) {
    switch (block) {
      case HdmiBlock::Hdmi: return bcm2835 ? 0x600 : 0x300;
      case HdmiBlock::Hd: return 0x100;
      case HdmiBlock::Cec: return 0x100;
      case HdmiBlock::Csc: return 0x80;
      case HdmiBlock::Dvp: return 0x200;
      case HdmiBlock::Phy: return bcm2712 ? 0x300 : 0x80;
      case HdmiBlock::Ram: return 0x200;
      case HdmiBlock::Rm: return 0x80;
      case HdmiBlock::None: return 0;
    }
    return 0;
  }

  HdmiVariant variant_;
  std::unique_ptr<RegisterModel> blocks_[hardware::vc4_display::reg::kHdmiBlockCount];
};

}  // namespace drivertest
