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

// The bridge from this unit to the MemoryAndFifo unit (hardware::nv_memfifo), which carries the memory and channel machinery shared by
// every NVIDIA generation: the MemoryAndFifo description of a Maxwell/Pascal chip, the translation of its results into NvMaxwellStatus,
// and a register space that watches the reads a MemoryAndFifo call makes, so that a PRI error (section 6: "0xbadf....") is reported as
// one instead of being taken for data (MemoryAndFifo checks only for all-ones).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"

namespace hardware::nv_maxwell {

// The MemoryAndFifo description of `chip` (from its chipset). Unsupported when MemoryAndFifo does not know the chipset or places it in
// another generation (never for a chip nvmaxwell_describe accepted).
[[nodiscard]] NvMaxwellStatus nvmaxwell_memfifo_chip(const NvMaxwellChip& chip, nv_memfifo::NvMemFifoChip* out);

constexpr NvMaxwellStatus nvmaxwell_from_wait(nv_memfifo::NvMemFifoWait wait) {
  using W = nv_memfifo::NvMemFifoWait;
  switch (wait) {
    case W::Ok: return NvMaxwellStatus::Ok;
    case W::Timeout: return NvMaxwellStatus::Timeout;
    case W::BadArgument: return NvMaxwellStatus::BadArgument;
    case W::Unsupported: return NvMaxwellStatus::Unsupported;
    case W::NoDevice: return NvMaxwellStatus::DeviceLost;
  }
  return NvMaxwellStatus::BadArgument;
}

// Forwards every access to `inner` and remembers the first 32-bit read that was all-ones or a PRI error. Not synchronized (one call at a
// time, like the space it wraps).
class NvMaxwellReadWatch final : public driver::IRegisterSpace {
 public:
  explicit NvMaxwellReadWatch(driver::IRegisterSpace& inner) : inner_(inner) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    const uint64_t value = inner_.read(offset, bytes);
    if (bytes == 4 && bad_ == NvMaxwellStatus::Ok) bad_ = nvmaxwell_check_read(static_cast<uint32_t>(value));
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override { inner_.write(offset, bytes, value); }
  uint64_t length() const override { return inner_.length(); }
  // Ok, or DeviceLost / PrivError for the first bad read.
  NvMaxwellStatus bad_read() const { return bad_; }

 private:
  driver::IRegisterSpace& inner_;
  NvMaxwellStatus bad_ = NvMaxwellStatus::Ok;
};

}  // namespace hardware::nv_maxwell
