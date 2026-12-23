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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Access.hpp"

namespace hardware::intel_gen8 {

using namespace intel_mem;
namespace dl = intel_display_legacy;

MemStatus gen8_start_register_access(IntelMemUncore& uncore) {
  IntelMemForcewake& fw = uncore.forcewake();
  if (fw.reset() != ForcewakeStatus::Ok) [[unlikely]] return MemStatus::Dead;
  // 6.2: "then read the acknowledge register back".
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    ForcewakeRegisters r;
    if (!fw.registers_of(static_cast<Domain>(d), &r)) continue;
    if (uncore.bar0().read32(r.ack) == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  }
  if (!uncore.start()) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- 6.5

dl::IosfUnit IntelGen8Sideband::unit_of(Unit unit) {
  switch (unit) {
    case Unit::Punit: return dl::iosf::kPunit;
    case Unit::Nc: return dl::iosf::kNc;
    case Unit::Cck: return dl::iosf::kCck;
  }
  return dl::iosf::kPunit;
}

bool IntelGen8Sideband::read(Unit unit, uint32_t reg, uint32_t* value) {
  const dl::SidebandStatus status = sideband_.iosf_read(unit_of(unit), reg, value);
  __atomic_store_n(&last_, static_cast<uint8_t>(status), __ATOMIC_RELAXED);
  return status == dl::SidebandStatus::Ok;
}

bool IntelGen8Sideband::write(Unit unit, uint32_t reg, uint32_t value) {
  const dl::SidebandStatus status = sideband_.iosf_write(unit_of(unit), reg, value);
  __atomic_store_n(&last_, static_cast<uint8_t>(status), __ATOMIC_RELAXED);
  return status == dl::SidebandStatus::Ok;
}

// ---------------------------------------------------------------- 9.2

bool IntelGen8Aperture::in_window(uint64_t offset, uint64_t bytes) const {
  const uint64_t length = aperture_.length();
  return offset <= length && bytes <= length - offset;
}

void IntelGen8Aperture::copy_in(uint64_t offset, ConstByteView data) {
  uint64_t i = 0;
  const uint64_t n = data.size();
  while (i < n && ((offset + i) & 3u) != 0) {
    aperture_.write8(offset + i, data[i]);
    ++i;
  }
  for (; n - i >= 4; i += 4) {
    const uint32_t word = uint32_t{data[i]} | (uint32_t{data[i + 1]} << 8) | (uint32_t{data[i + 2]} << 16) | (uint32_t{data[i + 3]} << 24);
    aperture_.write32(offset + i, word);
  }
  for (; i < n; ++i) aperture_.write8(offset + i, data[i]);
}

void IntelGen8Aperture::copy_out(uint64_t offset, ByteView data) {
  uint64_t i = 0;
  const uint64_t n = data.size();
  while (i < n && ((offset + i) & 3u) != 0) {
    data[i] = aperture_.read8(offset + i);
    ++i;
  }
  for (; n - i >= 4; i += 4) {
    const uint32_t word = aperture_.read32(offset + i);
    data[i] = static_cast<uint8_t>(word);
    data[i + 1] = static_cast<uint8_t>(word >> 8);
    data[i + 2] = static_cast<uint8_t>(word >> 16);
    data[i + 3] = static_cast<uint8_t>(word >> 24);
  }
  for (; i < n; ++i) data[i] = aperture_.read8(offset + i);
}

MemStatus IntelGen8Aperture::write(uint64_t offset, ConstByteView data) {
  if (!in_window(offset, data.size())) [[unlikely]] return MemStatus::BadArgument;
  if (serialized()) {
    kernel::ScopedMutex lock(ggtt_.aperture_lock());
    copy_in(offset, data);
  } else {
    copy_in(offset, data);
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Aperture::read(uint64_t offset, ByteView data) {
  if (!in_window(offset, data.size())) [[unlikely]] return MemStatus::BadArgument;
  if (serialized()) {
    kernel::ScopedMutex lock(ggtt_.aperture_lock());
    copy_out(offset, data);
  } else {
    copy_out(offset, data);
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
