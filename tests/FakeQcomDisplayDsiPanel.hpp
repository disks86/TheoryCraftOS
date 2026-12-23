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

// Host tests only: the DSI host's command DMA engine and a DSI panel behind it, written from docs/Hardware/Qualcomm/DisplayMdpDpu.md
// 13.1 and 13.2 and the DsiRegisters companion, on a drivertest::RegisterModel of the host's registers.
//
// Assumptions of this model:
//  - A write of 1 to TRIG_DMA sends the batch at DMA_BASE (the test's memory: the bus address is the pointer) of DMA_LEN bytes at once.
//    The batch is parsed in the layout of 13.1 ([hdr1, hdr2, hdr0, flags], long payloads padded to 4 with 0xff); a malformed batch,
//    a last-packet flag anywhere but on the final packet, or a read without the response flag is recorded in violations.
//  - "Set maximum return packet size" sets how many bytes the panel returns. A DCS or generic read returns the panel's memory from its
//    first byte (13.1: "the panel always returns from the first byte"): a short read response (one or two bytes) when the maximum is
//    at most 2, else a long read response of min(maximum, memory size) bytes with two CRC bytes. ECC and CRC are written as 0.
//  - The 16-byte read-back window holds the last 16 bytes of the response; bytes before the response are 0xee. RDBK_DATA3 holds
//    the oldest four (byte-swapped: the oldest byte in [31:24]), RDBK_DATA0 the newest. RDBK_DATA_CTRL COUNT [23:16] is the number
//    of bytes received when `report_count` is set.
//  - CMD_DMA_DONE is set in INTR_CTRL when the batch has been sent (unless `complete_dma` is false). INTR_CTRL's status bits are
//    write-one-to-clear; VIDEO_DONE is set whenever the driver enables its interrupt and `video_done_arrives` is true.
//  - Switches for points the document leaves open: `answer_ack_error` (the panel answers a read with an acknowledge-and-error
//    report), `append_report` (a report appended after a good answer, as downstream describes), `short_answers` (false: the panel
//    answers every read with a long response).
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomDisplayDsiPanel {
 public:
  struct Packet {
    uint8_t channel, type, flags;
    std::vector<uint8_t> payload;   // long: the payload; short: the two header data bytes
  };

  std::vector<uint8_t> memory;   // what reads return
  bool report_count = true;
  bool complete_dma = true;
  bool video_done_arrives = true;
  bool answer_ack_error = false;
  uint16_t ack_error = 0;
  bool append_report = false;
  bool short_answers = true;
  std::vector<Packet> sent;
  std::vector<uint32_t> batch_lengths;
  std::vector<std::string> violations;
  uint32_t max_return = 1;
  uint32_t reads = 0;

  FakeQcomDisplayDsiPanel(RegisterModel& regs, uint32_t shift) : regs_(regs), shift_(shift) {
    namespace d = hardware::qcom_display::dsi_reg::dsi;
    namespace irq = hardware::qcom_display::dsi_reg::dsi_irq;
    regs_.define(at(d::kIntrCtrl)).write_one_to_clear(irq::kCmdDmaDone | irq::kCmdMdpDone | irq::kVideoDone | irq::kBtaDone | irq::kError)
        .on_write([this](uint64_t value) {
          if ((value & irq::kMaskVideoDone) != 0 && video_done_arrives) regs_.poke_bits(at(d::kIntrCtrl), irq::kVideoDone);
        });
    regs_.define(at(d::kTrigDma)).on_write([this](uint64_t value) {
      if (value & 1) send_batch();
    });
  }

  uint32_t at(uint32_t v2_offset) const { return v2_offset + shift_; }

 private:
  void send_batch() {
    namespace d = hardware::qcom_display::dsi_reg::dsi;
    namespace irq = hardware::qcom_display::dsi_reg::dsi_irq;
    const uint64_t base = regs_.peek(at(d::kDmaBase));
    const uint32_t length = static_cast<uint32_t>(regs_.peek(at(d::kDmaLen)));
    batch_lengths.push_back(length);
    const uint8_t* bytes = hardware::driver::dma_pointer(base);
    uint32_t offset = 0;
    bool last_seen = false;
    while (offset < length) {
      if (length - offset < 4) {
        violations.push_back("batch ends inside a header");
        break;
      }
      Packet p;
      const uint8_t hdr1 = bytes[offset], hdr2 = bytes[offset + 1], hdr0 = bytes[offset + 2];
      p.flags = bytes[offset + 3];
      p.channel = hdr0 >> 6;
      p.type = hdr0 & 0x3f;
      offset += 4;
      if (last_seen) violations.push_back("a packet after the one marked last");
      if (p.flags & 0x40) {
        const uint32_t count = hdr1 | uint32_t{hdr2} << 8;
        const uint32_t padded = (count + 3) & ~3u;
        if (padded > length - offset) {
          violations.push_back("long payload beyond DMA_LEN");
          break;
        }
        p.payload.assign(bytes + offset, bytes + offset + count);
        for (uint32_t i = count; i < padded; ++i)
          if (bytes[offset + i] != 0xff) violations.push_back("padding is not 0xff");
        offset += padded;
      } else {
        p.payload = {hdr1, hdr2};
      }
      last_seen = (p.flags & 0x80) != 0;
      if (offset == length && !last_seen) violations.push_back("final packet not marked last");
      sent.push_back(p);
      react(p);
    }
    if (complete_dma) regs_.poke_bits(at(d::kIntrCtrl), irq::kCmdDmaDone);
  }

  void react(const Packet& p) {
    if (p.type == 0x37) {
      max_return = p.payload[0] | uint32_t{p.payload[1]} << 8;
      return;
    }
    const bool dcs = p.type == 0x06;
    const bool generic = p.type == 0x04 || p.type == 0x14 || p.type == 0x24;
    if (!dcs && !generic) return;
    if ((p.flags & 0x20) == 0) violations.push_back("read without the response flag");
    ++reads;
    std::vector<uint8_t> stream;
    if (answer_ack_error) {
      stream = {0x02, static_cast<uint8_t>(ack_error), static_cast<uint8_t>(ack_error >> 8), 0};
    } else if (short_answers && max_return <= 2) {
      const uint8_t length = max_return >= 2 && memory.size() >= 2 ? 2 : 1;
      const uint8_t type = dcs ? (length == 2 ? 0x22 : 0x21) : (length == 2 ? 0x12 : 0x11);
      stream = {type, memory.empty() ? uint8_t{0} : memory[0], length == 2 ? memory[1] : uint8_t{0}, 0};
    } else {
      const uint32_t n = max_return < memory.size() ? max_return : static_cast<uint32_t>(memory.size());
      stream = {static_cast<uint8_t>(dcs ? 0x1c : 0x1a), static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), 0};
      stream.insert(stream.end(), memory.begin(), memory.begin() + n);
      stream.push_back(0);
      stream.push_back(0);
    }
    if (append_report && !answer_ack_error) {
      stream.push_back(0x02);
      stream.push_back(static_cast<uint8_t>(ack_error));
      stream.push_back(static_cast<uint8_t>(ack_error >> 8));
      stream.push_back(0);
    }
    uint8_t window[16];
    for (uint8_t& b : window) b = 0xee;
    const size_t keep = stream.size() < 16 ? stream.size() : 16;
    for (size_t i = 0; i < keep; ++i) window[16 - keep + i] = stream[stream.size() - keep + i];
    namespace d = hardware::qcom_display::dsi_reg::dsi;
    for (uint32_t reg = 0; reg < 4; ++reg) {
      const uint8_t* w = window + 4 * (3 - reg);
      regs_.poke(at(d::kRdbkData + 4 * reg), uint32_t{w[0]} << 24 | uint32_t{w[1]} << 16 | uint32_t{w[2]} << 8 | w[3]);
    }
    regs_.poke(at(d::kRdbkDataCtrl), report_count ? (static_cast<uint32_t>(stream.size()) & 0xff) << 16 : 0);
  }

  RegisterModel& regs_;
  uint32_t shift_;
};

}  // namespace drivertest
