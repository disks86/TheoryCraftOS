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

// Hang detection, error capture and reset of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 14.3, 15.2): the software hang check (a request
// outstanding past a timeout while ACTHD and RING_HEAD stand still), the error state of 14.3 with the INSTDONE and PGTBL_ER decodes, the
// two GDRST pulses of Gen3, and the recovery sequence after it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"

namespace hardware::intel_gen3 {

// 14.3: the state to record before recovery.
struct ErrorState {
  uint32_t ring_head = 0, ring_tail = 0, ring_start = 0, ring_ctl = 0;
  uint32_t acthd = 0, ipeir = 0, ipehr = 0, instdone = 0, instpm = 0, eir = 0, pgtbl_er = 0;
  uint32_t bbaddr = 0;      // Gen3
  uint32_t dma_fadd = 0;    // Gen2
  uint32_t fences[16] = {};
  uint32_t fence_count = 0;
  uint32_t seqno = 0;       // the status page's sequence number
};
void capture_error_state(const Chip& chip, driver::IRegisterSpace& mmio, const IntelGen3Engine& engine, ErrorState* out);

// INSTDONE (5.4): a set bit is an idle unit. The units of `instdone` that are busy (bit clear), as a mask of the defined bits.
uint32_t instdone_busy_units(const Chip& chip, uint32_t instdone);
// The name of INSTDONE bit `bit` for the chip's generation (5.4 table); null for an undefined bit.
const char* instdone_unit_name(const Chip& chip, uint32_t bit);
// PGTBL_ER (5.2). Gen3: the name of flag `bit` (null if undefined). Gen2: both decodings of the client and the error.
const char* pgtbl_er_gen3_name(uint32_t bit);
struct Gen2PageTableError {
  const char* igt_client = nullptr;    // bits 6:3
  const char* i810_client = nullptr;   // bits 5:3
  const char* igt_error = nullptr;     // bits 2:0
  const char* i810_error = nullptr;
  uint32_t i810_address = 0;           // bits 31:12 in the i810 decoding
};
Gen2PageTableError decode_gen2_pgtbl_er(uint32_t value);

// 14.3: the software hang check, sampled from a periodic timer while requests are outstanding.
class IntelGen3HangCheck {
 public:
  explicit IntelGen3HangCheck(uint64_t timeout_us) : timeout_us_(timeout_us) {}
  // True when `seqno` (the oldest outstanding request) has not moved, nor ACTHD or RING_HEAD, for the timeout.
  bool sample(uint64_t now_us, bool outstanding, uint32_t completed, uint32_t acthd, uint32_t ring_head);
  void reset() { valid_ = false; }

 private:
  uint64_t timeout_us_;
  uint64_t since_ = 0;
  uint32_t completed_ = 0, acthd_ = 0, head_ = 0;
  bool valid_ = false;
};

// 15.2 GDRST through 0:2.0's configuration space. Gen2: Unsupported (no usable reset). Timeout for a pulse that does not complete.
class IntelGen3Gdrst {
 public:
  static constexpr uint64_t kSettleUs = 50, kPollTimeoutUs = 50'000, kPollUs = 10;
  [[nodiscard]] static Status pulse(const Chip& chip, driver::IRegisterSpace& device_config, driver::ITimeSource& time);
};

// What the display code does around a reset (the reset clears its state: DisplayLegacy.md).
class IIntelGen3DisplayReset {
 public:
  virtual void save() = 0;
  [[nodiscard]] virtual bool restore() = 0;

 protected:
  constexpr IIntelGen3DisplayReset() = default;
  ~IIntelGen3DisplayReset() = default;
};

struct ResetParts {
  const Chip* chip = nullptr;
  driver::IRegisterSpace* mmio = nullptr;
  driver::IRegisterSpace* bridge = nullptr;         // 0:0.0
  driver::IRegisterSpace* device_config = nullptr;  // 0:2.0
  driver::ITimeSource* time = nullptr;
  IntelGen3Engine* engine = nullptr;
  IntelGen3Interrupts* interrupts = nullptr;
  IntelGen3Gtt* gtt = nullptr;
  IntelGen3Fences* fences = nullptr;
  IIntelGen3DisplayReset* display = nullptr;
  uint32_t saved_pgtbl_ctl = 0;
};
// 15.2 recovery: stop the ring, disable interrupts, save the display, the GDRST pulse, then the GTT enable, the error clear, the fences,
// the clock gating, the display, the ring restarted past the guilty request, interrupts enabled. The first failing step's status;
// BadArgument when a part is missing.
[[nodiscard]] Status reset_and_recover(const ResetParts& parts);

}  // namespace hardware::intel_gen3
