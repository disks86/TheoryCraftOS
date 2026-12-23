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

// Plain register access to an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 6.1).
//
// IntelXe2Mmio is the register space every other part of the unit uses. It sits on BAR 0 and adds:
//   - workaround 15015404425: on Lunar Lake, and on Panther Lake while the media stepping is below B0, four writes of 0 to the dummy
//     register 0x130030 before every read (whatever its width);
//   - the media GT displacement: gt_offset() moves an offset below 0x40000 by 0x380000 for the media GT;
//   - the 64-bit read rule: upper half, lower half, upper half again, at most 5 times until the two upper halves agree;
//   - the back-off poll: 10 us, doubling, each step capped at 100 ms and at the time left, one last read after the timeout.
//
// It is an IRegisterSpace, so the wave 1 classes (forcewake, steering) run on it and get the workaround on their reads too.
// Threading: no state is changed by an access, so any number of threads may use one instance; a read-modify-write is the caller's to
// serialise, as for any register space.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kMediaGtDisplacement = 0x380000;
inline constexpr uint32_t kGtLocalLimit = 0x40000;       // offsets below this are per GT
inline constexpr uint32_t kRegisterWindowBytes = 4u << 20;
inline constexpr uint32_t kDummyRegister = 0x130030;     // workaround 15015404425
inline constexpr uint32_t kDummyWrites = 4;
inline constexpr uint32_t kRead64Tries = 5;
inline constexpr uint64_t kPollFirstStepUs = 10;
inline constexpr uint64_t kPollMaxStepUs = 100'000;
inline constexpr uint64_t kPollAtomicMaxStepUs = 10;     // the atomic variant never waits longer than this per step

// Workaround 15015404425 applies (6.1, 16.1). Wildcat Lake is handled as Panther Lake (1.1).
bool needs_dummy_read_writes(Xe2Platform platform, uint8_t media_revision);

// The offset of a GT's register: + 0x380000 for the media GT when it is below 0x40000 (6.1).
constexpr uint64_t gt_offset(Gt gt, uint64_t offset) {
  return (gt == Gt::Media && offset < kGtLocalLimit) ? offset + kMediaGtDisplacement : offset;
}

struct Read64Result {
  uint64_t value = 0;
  bool consistent = false;   // the two upper halves agreed within kRead64Tries; Linux uses the last pair either way
};

class IntelXe2Mmio final : public driver::IRegisterSpace {
 public:
  // `bar0` is BAR 0 from its start (the register window and, past 8 MiB, the GGTT). `dummy_writes` enables workaround 15015404425.
  IntelXe2Mmio(driver::IRegisterSpace& bar0, bool dummy_writes) : bar0_(bar0), dummy_writes_(dummy_writes) {}
  IntelXe2Mmio(const IntelXe2Mmio&) = delete;
  IntelXe2Mmio& operator=(const IntelXe2Mmio&) = delete;

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override { bar0_.write(offset, bytes, value); }
  uint64_t length() const override { return bar0_.length(); }

  bool dummy_writes() const { return __atomic_load_n(&dummy_writes_, __ATOMIC_RELAXED); }
  // Turned on once the media stepping is known (7.1: GMD_ID is read before the workaround can be decided).
  void set_dummy_writes(bool on) { __atomic_store_n(&dummy_writes_, on, __ATOMIC_RELAXED); }

  // A register of one GT.
  uint32_t read_gt(Gt gt, uint32_t offset) { return read32(gt_offset(gt, offset)); }
  void write_gt(Gt gt, uint32_t offset, uint32_t value) { write32(gt_offset(gt, offset), value); }

  // 6.1: a 64-bit register as two halves at `offset` (lower) and `offset + 4` (upper).
  Read64Result read64_halves(uint64_t offset);

  // 6.1: waits until (register & mask) == expected with the back-off. True on success; `last` gets the final value read either way.
  [[nodiscard]] bool wait_for(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                              uint32_t* last = nullptr);
  // The atomic variant: the same, but no step is longer than kPollAtomicMaxStepUs (for callers that must not sleep).
  [[nodiscard]] bool wait_for_atomic(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time,
                                     uint64_t timeout_us, uint32_t* last = nullptr);

 private:
  bool wait(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t max_step_us,
            uint32_t* last);

  driver::IRegisterSpace& bar0_;
  bool dummy_writes_;
};

// The registers of one GT as the wave 1 GuC/HuC/GSC library addresses them (one register space per GT): an offset below 0x40000 is the
// GT's own and takes the media displacement on the media GT; every other offset is the same for both GTs (6.1). Reads go through
// IntelXe2Mmio, so they get workaround 15015404425 too. Stateless: as thread-safe as IntelXe2Mmio.
class IntelXe2GtRegisters final : public driver::IRegisterSpace {
 public:
  IntelXe2GtRegisters(IntelXe2Mmio& mmio, Gt gt) : mmio_(mmio), gt_(gt) {}
  IntelXe2GtRegisters(const IntelXe2GtRegisters&) = delete;
  IntelXe2GtRegisters& operator=(const IntelXe2GtRegisters&) = delete;

  uint64_t read(uint64_t offset, uint8_t bytes) override { return mmio_.read(gt_offset(gt_, offset), bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override { mmio_.write(gt_offset(gt_, offset), bytes, value); }
  uint64_t length() const override { return mmio_.length(); }
  Gt gt() const { return gt_; }

 private:
  IntelXe2Mmio& mmio_;
  Gt gt_;
};

}  // namespace hardware::intel_xe2
