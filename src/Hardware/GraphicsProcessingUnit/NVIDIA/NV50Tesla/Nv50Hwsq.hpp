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

// The PBUS hardware sequencer of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 15.2): a script builder for the byte code (data
// loads, register writes with the short 16-bit forms when the high half is unchanged, flag overrides and releases, event waits, timed
// waits, the end byte) with a register shadow so that a masked write inside a script is computed from the value the register will have
// at that point, the word packing with the 0x7f padding, and the upload-and-run sequence of G80-G92 and G94+.
//
// The flag opcodes are named by the state the flag takes (envytools): override_flag(16, true) emits 0xb0, which nvkm calls "set flag
// 0x10 to 0" and which pauses the memory controller (FB_PAUSE). While memory is paused the CPU cannot even read registers (16), so the
// whole of a reclock between pause and resume is in one script.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kHwsqDebug6 = 0x001098, kHwsqStart = 0x001304, kHwsqStatus = 0x001308, kHwsqTrigger = 0x00130c,
                          kHwsqEntryHigh = 0x001318;
inline constexpr uint32_t kHwsqEnable = 1u << 3, kHwsqOverrideRead = 1u << 4, kHwsqBusy = 1u << 8;
inline constexpr uint8_t kHwsqFlagFbPause = 16;
inline constexpr uint8_t kHwsqEventFbPaused = 0, kHwsqEventHead0Vblank = 1, kHwsqEventHead0Hblank = 2, kHwsqEventHead1Vblank = 3,
                         kHwsqEventHead1Hblank = 4;
inline constexpr uint32_t kHwsqMaxBytes = 512;
inline constexpr uint64_t kHwsqTimeoutUs = 2'000'000;

enum class Nv50HwsqStatus : uint8_t {
  Ok,
  TooLong,       // the script does not fit 512 bytes, or the chip's 64 / 128 words
  BadOperand,    // a flag or event above 31, an event value other than 0 or 1, a register not in BAR0, a wait too long to encode
  Timeout,       // 0x1308 bit 8 stayed set for 2 s
  DeviceLost,    // all-ones
};
const char* nv50_hwsq_status_name(Nv50HwsqStatus status);

// One register the script may read-modify-write: the value it has when the script starts (read by the CPU before the upload).
struct Nv50HwsqRegister {
  uint32_t address = 0;
  uint32_t value = 0;
};

class Nv50HwsqScript {
 public:
  static constexpr uint32_t kMaxShadow = 32;

  Nv50HwsqScript() = default;

  // The register shadow: `address` holds `value` when the script starts. False when the shadow is full.
  [[nodiscard]] bool track(uint32_t address, uint32_t value);
  // The value the script has given `address` so far (the tracked start value if nothing was written); false if it is not tracked.
  [[nodiscard]] bool shadow(uint32_t address, uint32_t* value) const;

  // Register write (0xe2/0x42 data, then 0xe0/0x40 address-and-write; the short forms when the high half is unchanged).
  void write(uint32_t address, uint32_t value);
  // (shadow & ~mask) | value, written only when it changes the register (BadOperand if the register is not tracked).
  void mask(uint32_t address, uint32_t mask, uint32_t value);
  // 0xa0 + flag (state 1) or 0xc0 + flag (state 0); 0x80 + flag releases the override.
  void override_flag(uint8_t flag, bool state);
  void release_flag(uint8_t flag);
  // 0x5f event value.
  void wait_event(uint8_t event, uint8_t value);
  // At least `us` microseconds (len x 4^shift units of 1 us, len 1..3, as few units as one byte allows).
  void wait_us(uint64_t us);
  // The FB_PAUSE pair of 15.2: pause (0xb0, wait FB_PAUSED = 1) and resume (0xd0, wait FB_PAUSED = 0).
  void pause_memory() {
    override_flag(kHwsqFlagFbPause, true);
    wait_event(kHwsqEventFbPaused, 1);
  }
  void resume_memory() {
    override_flag(kHwsqFlagFbPause, false);
    wait_event(kHwsqEventFbPaused, 0);
  }

  // Ends the script (0x7f) and packs it: little-endian words, the last one padded with 0x7f, (bytes + 4) / 4 words.
  [[nodiscard]] Nv50HwsqStatus finish();
  Nv50HwsqStatus status() const { return status_; }
  ConstByteView bytes() const { return ConstByteView(bytes_, length_); }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_, word_count_); }
  uint32_t word_count() const { return word_count_; }

 private:
  void put(uint8_t byte);
  void fail(Nv50HwsqStatus status) {
    if (status_ == Nv50HwsqStatus::Ok) status_ = status;
  }

  uint8_t bytes_[kHwsqMaxBytes + 4] = {};
  uint32_t length_ = 0;
  uint32_t words_[(kHwsqMaxBytes + 4) / 4] = {};
  uint32_t word_count_ = 0;
  bool finished_ = false;
  bool have_data_ = false, have_address_ = false;
  uint32_t data_ = 0, address_ = 0;
  Nv50HwsqRegister shadow_[kMaxShadow];
  uint32_t shadow_count_ = 0;
  Nv50HwsqStatus status_ = Nv50HwsqStatus::Ok;
};

// Uploads and runs a finished script (15.2 "Execution"): HWSQ_ENABLE off, 0x1304 = 0 (and 0x1318 = 0 on G94+), the words at the chip's
// code address, 0x1098 bits 4:3 set, 0x130c = 3 (G80-G92) or 1 (G94+), then 0x1308 bit 8 polled clear for 2 s.
[[nodiscard]] Nv50HwsqStatus nv50_hwsq_run(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                           const Nv50HwsqScript& script);

}  // namespace hardware::nv_nv50
