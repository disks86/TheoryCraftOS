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

// The bit writers the VCN encode sessions use for the headers they write on the CPU (AmdVideoH264Headers, AmdVideoHevcHeaders):
//
// - BitSink: bits MSB first into a fixed view, with the Exp-Golomb codes of H.264 9.1 / H.265 9.2 and the RBSP trailing bits.
// - NalSink: Annex B NAL units (a four-byte start code, the NAL header, the RBSP with an emulation-prevention byte 0x03 before any byte
//   0x00..0x03 that follows two zero bytes).
// - SliceHeaderTemplate: the slice-header packet of docs/Hardware/AMD/VideoCodecs.md 10.6: up to 16 dwords of header bits (MSB first: the
//   first bit is bit 31 of dword 0) and up to 16 (instruction, bit count) pairs, the last of them END. Bits written since the last
//   instruction become one COPY of that many bits when an instruction is inserted or the template is finished.
//
// Every writer stops at the end of its view and reports the overflow instead of writing past it.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

class BitSink {
 public:
  explicit BitSink(ByteView out) : out_(out) {}
  void bit(uint32_t b) {
    if (position_ >= out_.size() * 8) [[unlikely]] {
      failed_ = true;
      return;
    }
    const uint8_t mask = static_cast<uint8_t>(0x80u >> (position_ & 7));
    uint8_t& byte = out_[position_ >> 3];
    byte = static_cast<uint8_t>((byte & ~mask) | (b & 1 ? mask : 0));
    ++position_;
  }
  void put(uint64_t value, uint32_t count) {
    for (uint32_t i = count; i-- > 0;) bit(static_cast<uint32_t>(value >> i) & 1);
  }
  // ue(v): the Exp-Golomb code of v.
  void ue(uint32_t v) {
    const uint64_t x = uint64_t{v} + 1;
    const uint32_t length = 63 - static_cast<uint32_t>(__builtin_clzll(x));
    put(0, length);
    put(x, length + 1);
  }
  // se(v) maps 1, -1, 2, -2 ... to 1, 2, 3, 4 ...
  void se(int32_t v) { ue(v > 0 ? 2 * static_cast<uint32_t>(v) - 1 : 2 * (0u - static_cast<uint32_t>(v))); }
  // rbsp_trailing_bits: rbsp_stop_one_bit and the alignment zeros.
  void trailing() {
    bit(1);
    while ((position_ & 7) != 0 && !failed_) bit(0);
  }
  uint64_t position() const { return position_; }
  bool ok() const { return !failed_; }

 private:
  ByteView out_;
  uint64_t position_ = 0;
  bool failed_ = false;
};

class NalSink {
 public:
  explicit NalSink(ByteView out) : out_(out) {}
  // One NAL unit: `header` (one byte in H.264, two in H.265) and the RBSP, emulation prevention over both.
  void nal(ConstByteView header, ConstByteView rbsp) {
    static constexpr uint8_t kStartCode[] = {0, 0, 0, 1};
    for (uint8_t b : kStartCode) raw(b);
    uint32_t zeros = 0;
    auto put = [&](uint8_t b) {
      if (zeros >= 2 && b <= 3) {
        raw(3);
        zeros = 0;
      }
      raw(b);
      zeros = b == 0 ? zeros + 1 : 0;
    };
    for (uint8_t b : header) put(b);
    for (uint8_t b : rbsp) put(b);
  }
  uint64_t size() const { return position_; }
  bool ok() const { return !failed_; }

 private:
  void raw(uint8_t b) {
    if (position_ >= out_.size()) [[unlikely]] {
      failed_ = true;
      return;
    }
    out_[position_++] = b;
  }
  ByteView out_;
  uint64_t position_ = 0;
  bool failed_ = false;
};

class SliceHeaderTemplate {
 public:
  static constexpr uint32_t kTemplateDwords = kRencodeSliceHeaderTemplateMaxTemplateSizeInDwords;
  static constexpr uint32_t kInstructions = kRencodeSliceHeaderTemplateMaxNumInstructions;

  SliceHeaderTemplate() : bits_(ByteView(bytes_)) {}
  SliceHeaderTemplate(const SliceHeaderTemplate&) = delete;
  SliceHeaderTemplate& operator=(const SliceHeaderTemplate&) = delete;

  BitSink& bits() { return bits_; }
  // The bits written so far as a COPY, then `instruction` (bit count 0: the firmware knows the value's length).
  void insert(uint32_t instruction) {
    copy();
    add(instruction, 0);
  }
  // The remaining bits as a COPY, END, and the packed template into `out`. False when the bits or the instructions did not fit.
  [[nodiscard]] bool finish(VcnEncSliceHeader* out) {
    copy();
    add(kRencodeHeaderInstructionEnd, 0);
    if (!bits_.ok() || overflow_) [[unlikely]] return false;
    for (uint32_t i = 0; i < kTemplateDwords; ++i) {
      header_.header_template[i] = (uint32_t{bytes_[i * 4]} << 24) | (uint32_t{bytes_[i * 4 + 1]} << 16) |
                                   (uint32_t{bytes_[i * 4 + 2]} << 8) | uint32_t{bytes_[i * 4 + 3]};
    }
    *out = header_;
    return true;
  }

 private:
  void copy() {
    if (bits_.position() == copied_) return;
    add(kRencodeHeaderInstructionCopy, static_cast<uint32_t>(bits_.position() - copied_));
    copied_ = bits_.position();
  }
  void add(uint32_t instruction, uint32_t count) {
    if (count_ >= kInstructions) [[unlikely]] {
      overflow_ = true;
      return;
    }
    header_.instruction[count_] = instruction;
    header_.num_bits[count_] = count;
    ++count_;
  }

  uint8_t bytes_[kTemplateDwords * 4] = {};
  BitSink bits_;
  VcnEncSliceHeader header_;
  uint32_t count_ = 0;
  uint64_t copied_ = 0;
  bool overflow_ = false;
};

}  // namespace hardware::amd_video::encode
