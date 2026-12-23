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

// Host tests only: the DDC (I2C) side of the Qualcomm HDMI block (DisplayMdpDpu.md 13.3) on a RegisterModel, with an E-DDC monitor
// (EDID at 0x50, segment pointer at 0x30), and the HDMI block with that bus and a hot-plug pin (FakeQcomDisplayHdmiBlock). Shared by
// QcomDisplayHdmiDdcTest, QcomDisplayHdmiOutputTest and QcomDisplayRegistrationTest.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "DriverEventLog.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// The DDC side of the HDMI block, written from 13.3 and the index bookkeeping of the reference driver: the bytes written through
// DDC_DATA (address bytes and write data, in order) feed the transactions; GO lays the FIFO out as address byte, write data or read
// data per transaction (so the read data of transaction i starts one entry after its address byte) against an EDID-like device at
// 0x50 with a segment pointer at 0x30, then raises SW_DONE_INT (when SW_DONE_MASK is set) and NACKn for an absent address. A read
// after an index write with RW gives one dummy word first.
struct FakeQcomDisplayHdmiDdcBus {
  RegisterModel& regs;
  std::vector<uint8_t> edid;          // 128 * blocks bytes
  uint8_t fifo[256] = {};
  std::vector<uint8_t> stream;        // what the driver wrote since the last index write
  uint32_t index = 0;
  uint32_t int_ctrl = 0;
  bool respond = true;                // raise SW_DONE after GO
  bool stuck = false;                 // SW_DONE_INT that an acknowledge does not clear
  bool dummy = false;                 // the next DDC_DATA read is the pipeline's dummy
  uint32_t gos = 0;
  std::vector<uint32_t> nack_addresses;

  explicit FakeQcomDisplayHdmiDdcBus(RegisterModel& m) : regs(m) {
    regs.define(hardware::qcom_display::hdmi_reg::hdmi::kDdcData).on_write([this](uint64_t v) {
      if (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcDataIndexWrite) index = (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcDataIndexMask) >> hardware::qcom_display::hdmi_reg::hdmi::kDdcDataIndexShift;
      if (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcDataDataRw) {
        dummy = true;
      } else {
        if ((v & hardware::qcom_display::hdmi_reg::hdmi::kDdcDataIndexWrite) && index == 0) stream.clear();
        stream.push_back(static_cast<uint8_t>((v & hardware::qcom_display::hdmi_reg::hdmi::kDdcDataDataMask) >> hardware::qcom_display::hdmi_reg::hdmi::kDdcDataDataShift));
        ++index;
      }
    }).on_read([this](uint64_t) -> uint64_t {
      if (dummy) {
        dummy = false;
        return 0x5a00;
      }
      const uint32_t i = index++ & 0xff;
      return (uint64_t{fifo[i]} << hardware::qcom_display::hdmi_reg::hdmi::kDdcDataDataShift) | (uint64_t{i} << hardware::qcom_display::hdmi_reg::hdmi::kDdcDataIndexShift);
    });
    regs.define(hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrl).on_write([this](uint64_t v) {
      if (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneAck) int_ctrl &= ~hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneInt;
      int_ctrl = (int_ctrl & hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneInt) | (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneMask);
    }).on_read([this](uint64_t) -> uint64_t { return int_ctrl | (stuck ? hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneInt : 0u); });
    regs.define(hardware::qcom_display::hdmi_reg::hdmi::kDdcCtrl).on_write([this](uint64_t v) {
      if (v & hardware::qcom_display::hdmi_reg::hdmi::kDdcCtrlGo) go((v & hardware::qcom_display::hdmi_reg::hdmi::kDdcCtrlTransactionCntMask) >> hardware::qcom_display::hdmi_reg::hdmi::kDdcCtrlTransactionCntShift);
    });
  }

  void go(uint32_t last) {
    ++gos;
    uint32_t status = 0, at = 0, in = 0, segment = 0, offset = 0;
    auto next = [&]() -> uint8_t { return in < stream.size() ? stream[in++] : 0; };
    for (uint32_t t = 0; t <= last; ++t) {
      const uint32_t tr = static_cast<uint32_t>(regs.peek(hardware::qcom_display::hdmi_reg::hdmi::kI2cTransactionReg + 4 * t));
      const uint32_t count = (tr & hardware::qcom_display::hdmi_reg::hdmi::kI2cTransactionRegCntMask) >> hardware::qcom_display::hdmi_reg::hdmi::kI2cTransactionRegCntShift;
      const bool read = (tr & hardware::qcom_display::hdmi_reg::hdmi::kI2cTransactionRegRw) != 0;
      const uint8_t address_byte = next();
      fifo[at++ & 0xff] = address_byte;
      const uint32_t address = address_byte >> 1;
      bool present = address == 0x50 || address == 0x30;
      for (uint32_t a : nack_addresses) present &= a != address;
      if (!present) {
        status |= hardware::qcom_display::hdmi_reg::hdmi::kDdcSwStatusNack0 << t;
        break;
      }
      if (read) {
        for (uint32_t i = 0; i < count; ++i) {
          const uint64_t byte = uint64_t{segment} * 256 + offset + i;
          fifo[at++ & 0xff] = byte < edid.size() ? edid[byte] : 0xff;
        }
        offset += count;
      } else {
        for (uint32_t i = 0; i < count; ++i) {
          const uint8_t byte = next();
          if (i == 0 && address == 0x30) segment = byte;
          if (i == 0 && address == 0x50) offset = byte;
          fifo[at++ & 0xff] = byte;
        }
      }
    }
    regs.poke(hardware::qcom_display::hdmi_reg::hdmi::kDdcSwStatus, status);
    if (respond && (int_ctrl & hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneMask)) int_ctrl |= hardware::qcom_display::hdmi_reg::hdmi::kDdcIntCtrlSwDoneInt;
  }
};


// The HDMI block: the DDC bus, and a hot-plug pin whose interrupt is pending after every change until acknowledged (HPD_INT_CTRL ACK).
struct FakeQcomDisplayHdmiBlock {
  RegisterModel regs;
  FakeQcomDisplayHdmiDdcBus ddc{regs};
  bool cable = false, pending = false;
  explicit FakeQcomDisplayHdmiBlock(EventLog* log = nullptr) : regs("hdmi", 0x600, log) {
    namespace hr = hardware::qcom_display::hdmi_reg::hdmi;
    regs.define(hr::kHpdIntStatus).on_read([this](uint64_t) -> uint64_t {
      return (cable ? hr::kHpdIntStatusCableDetected : 0u) | (pending ? hr::kHpdIntStatusInt : 0u);
    });
    regs.define(hr::kHpdIntCtrl).on_write([this](uint64_t v) {
      if (v & hr::kHpdIntCtrlIntAck) pending = false;
    });
  }
  void plug(bool on) {
    cable = on;
    pending = true;
  }
};

}  // namespace drivertest
