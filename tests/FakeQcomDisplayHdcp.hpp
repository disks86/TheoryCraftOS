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

// A fake HDCP 1.x receiver (DisplayMdpDpu.md 12.5.1, the HDCP port offsets) behind IHdcpReceiverPort and a model of the HDMI
// block's HDCP side, written from the document: the key state and An become ready after a few polls, RCVPORT_DATA3/4 read back the
// AKSV written to SW_LOWER/UPPER_AKSV, writing R0' to RCVPORT_DATA2_0 raises AUTH_SUCCESS (with RI_MATCHES) when the receiver got
// the transmitter's An and AKSV and the value is the receiver's R0', else AUTH_FAIL; the SHA engine collects the bytes fed to
// SHA_DATA and sets V_MATCHES when they are the receiver's KSV list (DONE on the last) and RCVPORT_DATA7..11 hold its V'. No HDCP
// cryptography is modelled: the transmitter hardware computes R0 and V, so the driver only moves the values.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiHdcp.hpp"
#include "RegisterModel.hpp"

namespace qcomtest {

namespace hr = hardware::qcom_display::hdmi_reg::hdmi;

struct FakeHdcpReceiver final : public hardware::qcom_display::IHdcpReceiverPort {
  uint8_t bksv[5] = {0x5a, 0x5a, 0x5a, 0x5a, 0x0f};   // 4 * 4 + 4 = 20 one-bits
  uint8_t bcaps = 0x80;                               // HDMI receiver, not a repeater
  uint16_t bstatus = 0;
  std::vector<uint8_t> ksv_list;
  uint8_t v[20] = {};
  uint8_t r0[2] = {0x34, 0x12};
  uint8_t an[8] = {}, aksv[5] = {};
  bool got_an = false, got_aksv = false;
  uint32_t ksv_read = 0;          // KSV FIFO position
  uint32_t fail_reads = 0;        // the next reads that fail
  uint32_t fifo_ready_after = 0;  // Bcaps reads before KSV FIFO ready
  uint32_t reads = 0, writes = 0;
  std::vector<uint8_t> read_offsets;

  bool hdcp_read(uint8_t offset, ArrayView<uint8_t> out) override {
    ++reads;
    read_offsets.push_back(offset);
    if (fail_reads) {
      --fail_reads;
      return false;
    }
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = byte_at(offset, static_cast<uint32_t>(i));
    if (offset == 0x43) ksv_read += static_cast<uint32_t>(out.size());
    if (offset == 0x40 && fifo_ready_after) --fifo_ready_after;
    return true;
  }
  bool hdcp_write(uint8_t offset, ArrayView<const uint8_t> data) override {
    ++writes;
    if (offset == 0x18 && data.size() == 8) {
      for (uint32_t i = 0; i < 8; ++i) an[i] = data[i];
      got_an = true;
    } else if (offset == 0x10 && data.size() == 5) {
      for (uint32_t i = 0; i < 5; ++i) aksv[i] = data[i];
      got_aksv = true;
      ksv_read = 0;   // a new authentication starts the FIFO again
    }
    return true;
  }
  uint8_t byte_at(uint8_t offset, uint32_t i) const {
    if (offset == 0x00 && i < 5) return bksv[i];
    if (offset == 0x08 && i < 2) return r0[i];
    if (offset == 0x40) return static_cast<uint8_t>(bcaps | (fifo_ready_after == 0 && (bcaps & 0x40) ? 0x20 : 0));
    if (offset == 0x41 && i < 2) return static_cast<uint8_t>(bstatus >> (8 * i));
    if (offset == 0x43) return ksv_read + i < ksv_list.size() ? ksv_list[ksv_read + i] : 0;
    if (offset >= 0x20 && offset < 0x34 && offset + i < 0x34) return v[offset - 0x20 + i];
    return 0;
  }
  void make_repeater(uint32_t devices) {
    bcaps = 0x80 | 0x40;
    bstatus = static_cast<uint16_t>(devices | 1u << 8);
    ksv_list.clear();
    for (uint32_t d = 0; d < devices * 5; ++d) ksv_list.push_back(static_cast<uint8_t>(0x30 + d * 3));
    for (uint32_t i = 0; i < 20; ++i) v[i] = static_cast<uint8_t>(0xc0 + i);
  }
};

struct FakeHdcpTransmitter {
  drivertest::RegisterModel& regs;
  FakeHdcpReceiver& rx;
  uint32_t key_polls = 3;          // LINK0_STATUS reads before the keys are valid
  uint32_t key_state = 3;
  uint32_t int_status = 0, int_mask = 0;
  bool ri_ok = false, v_ok = false, answer = true;
  uint32_t an0 = 0x11223344, an1 = 0x55667788;
  std::vector<uint8_t> sha;
  bool sha_done = false;
  uint32_t r0_writes = 0, sha_resets = 0;
  uint32_t fail_auth = 0;          // the next authentications that end in AUTH_FAIL

  FakeHdcpTransmitter(drivertest::RegisterModel& m, FakeHdcpReceiver& r) : regs(m), rx(r) {
    regs.poke(hr::kHdcpRcvportData5, an0);
    regs.poke(hr::kHdcpRcvportData6, an1);
    regs.poke(hr::kDdcHwStatus, hr::kDdcHwStatusDone);
    regs.poke(hr::kHdcpDdcStatus, hr::kHdcpDdcStatusXferDone);
    regs.define(hr::kHdcpLink0Status).on_read([this](uint64_t) -> uint64_t {
      if (key_polls) {
        --key_polls;
        return 2u << 28;   // checking
      }
      return uint64_t{key_state} << 28 | hr::kHdcpLink0StatusAn0Ready | hr::kHdcpLink0StatusAn1Ready |
             (ri_ok ? hr::kHdcpLink0StatusRiMatches : 0u) | (v_ok ? hr::kHdcpLink0StatusVMatches : 0u);
    });
    regs.define(hr::kHdcpRcvportData3).on_read([this](uint64_t) -> uint64_t { return regs.peek(hr::kHdcpSwLowerAksv); });
    regs.define(hr::kHdcpRcvportData4).on_read([this](uint64_t) -> uint64_t { return regs.peek(hr::kHdcpSwUpperAksv); });
    regs.define(hr::kHdcpRcvportData20).on_write([this](uint64_t value) {
      ++r0_writes;
      const uint32_t aksv_low = static_cast<uint32_t>(regs.peek(hr::kHdcpSwLowerAksv));
      bool match = rx.got_an && rx.got_aksv && value == (uint32_t{rx.r0[1]} << 8 | rx.r0[0]);
      for (uint32_t i = 0; i < 4; ++i) match &= rx.an[i] == static_cast<uint8_t>(an0 >> (8 * i)) && rx.an[4 + i] == static_cast<uint8_t>(an1 >> (8 * i));
      for (uint32_t i = 0; i < 4; ++i) match &= rx.aksv[i] == static_cast<uint8_t>(aksv_low >> (8 * i));
      match &= rx.aksv[4] == static_cast<uint8_t>(regs.peek(hr::kHdcpSwUpperAksv));
      if (fail_auth) {
        --fail_auth;
        match = false;
      }
      ri_ok = match;
      if (answer) int_status |= match ? hr::kHdcpIntCtrlAuthSuccessInt : hr::kHdcpIntCtrlAuthFailInt;
    });
    regs.define(hr::kHdcpIntCtrl).on_write([this](uint64_t v) {
      if (v & hr::kHdcpIntCtrlAuthSuccessAck) int_status &= ~hr::kHdcpIntCtrlAuthSuccessInt;
      if (v & hr::kHdcpIntCtrlAuthFailAck) int_status &= ~hr::kHdcpIntCtrlAuthFailInt;
      int_mask = static_cast<uint32_t>(v) & (hr::kHdcpIntCtrlAuthSuccessMask | hr::kHdcpIntCtrlAuthFailMask);
    }).on_read([this](uint64_t) -> uint64_t { return int_status | int_mask; });
    regs.define(hr::kHdcpShaCtrl).on_write([this](uint64_t v) {
      if (v & 1) {
        sha.clear();
        sha_done = false;
        ++sha_resets;
      }
    });
    regs.define(hr::kHdcpShaData).on_write([this](uint64_t v) {
      sha.push_back(static_cast<uint8_t>(v >> 16));
      if (v & hr::kHdcpShaDataDone) {
        sha_done = true;
        bool ok = sha == rx.ksv_list;
        for (uint32_t i = 0; i < 5; ++i) {
          uint32_t w = 0;
          for (uint32_t b = 0; b < 4; ++b) w |= uint32_t{rx.v[4 * i + b]} << (8 * b);
          ok &= regs.peek(hr::kHdcpRcvportData7 + 4 * i) == w;
        }
        v_ok = ok;
      }
    });
    regs.define(hr::kHdcpShaStatus).on_read([this](uint64_t) -> uint64_t {
      return hr::kHdcpShaStatusBlockDone | (sha_done ? hr::kHdcpShaStatusCompDone : 0u);
    });
  }
  // An AUTH_FAIL on the running link (a failed Ri check).
  void link_failure() {
    ri_ok = false;
    int_status |= hr::kHdcpIntCtrlAuthFailInt;
  }
};

}  // namespace qcomtest
