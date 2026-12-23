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

// The hardware I2C method of DCE3 and later (docs/Hardware/AMD/RadeonKmsCore.md 12.11; AtomBios.md 12.7): the ATOM table
// ProcessI2cChannelTransaction moves one transaction (START ... STOP) per run. A write carries at most 3 bytes (the first in ucRegIndex,
// up to two more in lpI2CDataOut), a read at most 255 bytes, which the table leaves at byte 0 of the scratch memory; longer messages are
// split into such chunks. A single zero-length message is a bus probe (a write with no data); a zero-length message among others is
// sent as nothing. Speed 50 kHz, the slave address shifted left by one, the line number is the line's I2C id from the BIOS record.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

class AmdRadeonAtomI2c final : public II2cBus {
 public:
  static constexpr uint32_t kMaxWrite = 3, kMaxRead = 255;
  static constexpr uint32_t kSpeedKhz = 50;

  AmdRadeonAtomI2c(IAmdRadeonAtomRunner& runner, uint8_t line_id) : runner_(runner), line_(line_id) {}
  // The messages in order; false at the first chunk the table does not report as done (nothing more is sent).
  bool transfer(ArrayView<Message> messages) override;
  // The result of the last failed chunk (AtomCall::Ok when the table ran and reported a failure status).
  AtomCall last_error() const { return last_error_; }
  uint32_t failed_chunks() const { return failed_; }

 private:
  [[nodiscard]] bool chunk(uint8_t address, bool read, ByteView data);

  IAmdRadeonAtomRunner& runner_;
  uint8_t line_;
  kernel::Mutex lock_;   // one transfer at a time on this line
  AtomCall last_error_ = AtomCall::Ok;
  uint32_t failed_ = 0;
};

}  // namespace hardware::amd_radeon
