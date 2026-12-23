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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Hwsq.hpp"

namespace hardware::nv_nv50 {

namespace {

constexpr uint8_t kOpData32 = 0xe2, kOpData16 = 0x42, kOpWrite32 = 0xe0, kOpWrite16 = 0x40, kOpRelease = 0x80, kOpSet1 = 0xa0,
                  kOpSet0 = 0xc0, kOpEventWait = 0x5f, kOpEnd = 0x7f;
constexpr uint32_t kBar0Bytes = 0x1000000;
constexpr uint32_t kAllOnes = 0xffffffffu;

}  // namespace

const char* nv50_hwsq_status_name(Nv50HwsqStatus status) {
  switch (status) {
    case Nv50HwsqStatus::Ok: return "ok";
    case Nv50HwsqStatus::TooLong: return "HWSQ: script too long";
    case Nv50HwsqStatus::BadOperand: return "HWSQ: bad script operand";
    case Nv50HwsqStatus::Timeout: return "HWSQ: script did not finish";
    case Nv50HwsqStatus::DeviceLost: return "HWSQ: device does not answer";
  }
  return "?";
}

bool Nv50HwsqScript::track(uint32_t address, uint32_t value) {
  for (Nv50HwsqRegister& r : ArrayView<Nv50HwsqRegister>(shadow_, shadow_count_)) {
    if (r.address == address) {
      r.value = value;
      return true;
    }
  }
  if (shadow_count_ >= kMaxShadow) [[unlikely]] return false;
  shadow_[shadow_count_++] = {address, value};
  return true;
}

bool Nv50HwsqScript::shadow(uint32_t address, uint32_t* value) const {
  for (const Nv50HwsqRegister& r : ArrayView<const Nv50HwsqRegister>(shadow_, shadow_count_)) {
    if (r.address == address) {
      *value = r.value;
      return true;
    }
  }
  return false;
}

void Nv50HwsqScript::put(uint8_t byte) {
  if (finished_ || length_ >= kHwsqMaxBytes) [[unlikely]] {
    fail(Nv50HwsqStatus::TooLong);
    return;
  }
  bytes_[length_++] = byte;
}

void Nv50HwsqScript::write(uint32_t address, uint32_t value) {
  if (address >= kBar0Bytes || (address & 3) != 0) [[unlikely]] {
    fail(Nv50HwsqStatus::BadOperand);
    return;
  }
  // The data value: a full load unless only its low half changes.
  if (!have_data_ || (data_ >> 16) != (value >> 16)) {
    put(kOpData32);
    for (uint32_t i = 0; i < 4; ++i) put(static_cast<uint8_t>(value >> (8 * i)));
  } else if (data_ != value) {
    put(kOpData16);
    put(static_cast<uint8_t>(value));
    put(static_cast<uint8_t>(value >> 8));
  }
  data_ = value;
  have_data_ = true;
  // The address write: the short form when the high half is the last address's.
  if (!have_address_ || (address_ >> 16) != (address >> 16)) {
    put(kOpWrite32);
    for (uint32_t i = 0; i < 4; ++i) put(static_cast<uint8_t>(address >> (8 * i)));
  } else {
    put(kOpWrite16);
    put(static_cast<uint8_t>(address));
    put(static_cast<uint8_t>(address >> 8));
  }
  address_ = address;
  have_address_ = true;
  for (Nv50HwsqRegister& r : ArrayView<Nv50HwsqRegister>(shadow_, shadow_count_)) {
    if (r.address == address) r.value = value;
  }
}

void Nv50HwsqScript::mask(uint32_t address, uint32_t mask, uint32_t value) {
  uint32_t current = 0;
  if (!shadow(address, &current)) [[unlikely]] {
    fail(Nv50HwsqStatus::BadOperand);
    return;
  }
  const uint32_t next = (current & ~mask) | value;
  if (next != current) write(address, next);
}

void Nv50HwsqScript::override_flag(uint8_t flag, bool state) {
  if (flag > 31) [[unlikely]] {
    fail(Nv50HwsqStatus::BadOperand);
    return;
  }
  put(static_cast<uint8_t>((state ? kOpSet1 : kOpSet0) + flag));
}

void Nv50HwsqScript::release_flag(uint8_t flag) {
  if (flag > 31) [[unlikely]] {
    fail(Nv50HwsqStatus::BadOperand);
    return;
  }
  put(static_cast<uint8_t>(kOpRelease + flag));
}

void Nv50HwsqScript::wait_event(uint8_t event, uint8_t value) {
  if (event > 31 || value > 1) [[unlikely]] {
    fail(Nv50HwsqStatus::BadOperand);
    return;
  }
  put(kOpEventWait);
  put(event);
  put(value);
}

void Nv50HwsqScript::wait_us(uint64_t us) {
  if (us == 0) return;
  // The smallest unit (4^shift us) that covers `us` with at most three of them, rounded up so the wait is never shorter.
  for (uint32_t shift = 0; shift <= 15; ++shift) {
    const uint64_t unit = uint64_t{1} << (2 * shift);
    const uint64_t count = (us + unit - 1) / unit;
    if (count <= 3) {
      put(static_cast<uint8_t>((shift << 2) | count));
      return;
    }
  }
  fail(Nv50HwsqStatus::BadOperand);
}

Nv50HwsqStatus Nv50HwsqScript::finish() {
  if (!finished_) {
    put(kOpEnd);
    finished_ = true;
  }
  if (status_ != Nv50HwsqStatus::Ok) [[unlikely]] return status_;
  // (bytes + 4) / 4 words; everything after the end byte is 0x7f.
  word_count_ = (length_ + 4) / 4;
  for (uint32_t w = 0; w < word_count_; ++w) {
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t at = w * 4 + i;
      const uint8_t byte = at < length_ ? bytes_[at] : kOpEnd;
      word |= uint32_t{byte} << (8 * i);
    }
    words_[w] = word;
  }
  return Nv50HwsqStatus::Ok;
}

Nv50HwsqStatus nv50_hwsq_run(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv50HwsqScript& script) {
  if (script.status() != Nv50HwsqStatus::Ok) [[unlikely]] return script.status();
  if (script.word_count() == 0 || chip.hwsq_code == 0) [[unlikely]] return Nv50HwsqStatus::BadOperand;
  if (script.word_count() > chip.hwsq_max_words) [[unlikely]] return Nv50HwsqStatus::TooLong;
  if (bar0.read32(kHwsqDebug6) == kAllOnes && bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return Nv50HwsqStatus::DeviceLost;
  bar0.clear_bits32(kHwsqDebug6, kHwsqEnable);
  bar0.write32(kHwsqStart, 0);
  if (chip.hwsq_entry_high) bar0.write32(kHwsqEntryHigh, 0);
  uint32_t at = chip.hwsq_code;
  for (uint32_t word : script.words()) {
    bar0.write32(at, word);
    at += 4;
  }
  bar0.set_bits32(kHwsqDebug6, kHwsqEnable | kHwsqOverrideRead);
  bar0.write32(kHwsqTrigger, chip.hwsq_trigger);
  uint32_t last = 0;
  if (!bar0.poll32(kHwsqStatus, kHwsqBusy, 0, time, kHwsqTimeoutUs, 10, &last)) [[unlikely]] {
    return last == kAllOnes ? Nv50HwsqStatus::DeviceLost : Nv50HwsqStatus::Timeout;
  }
  return Nv50HwsqStatus::Ok;
}

}  // namespace hardware::nv_nv50
