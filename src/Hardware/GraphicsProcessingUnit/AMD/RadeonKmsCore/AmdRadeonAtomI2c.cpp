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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomI2c.hpp"

namespace hardware::amd_radeon {

bool AmdRadeonAtomI2c::chunk(uint8_t address, bool read, ByteView data) {
  using P = atom::ps::ProcessI2cChannelTransactionParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcI2CSpeed, kSpeedKhz);
  if (read) {
    args.put8(P::kUcFlag, atom::def::kHwI2cRead);
    args.put8(P::kUcTransBytes, static_cast<uint32_t>(data.size()));
  } else {
    args.put8(P::kUcFlag, atom::def::kHwI2cWrite);
    // The first byte in ucRegIndex, the rest (at most two) in lpI2CDataOut; ucTransBytes counts the bytes after the first.
    uint32_t out = 0;
    for (uint64_t i = 1; i < data.size(); ++i) out |= uint32_t{data[i]} << (8 * (i - 1));
    args.put8(P::kUcRegIndex, data.size() != 0 ? data[0] : 0);
    args.put16(P::kLpI2CDataOut, out);
    args.put8(P::kUcTransBytes, data.size() != 0 ? static_cast<uint32_t>(data.size() - 1) : 0);
  }
  args.put8(P::kUcSlaveAddr, uint32_t{address} << 1);
  args.put8(P::kUcLineNumber, line_);
  const AtomCall result = runner_.run(atom::cmd::kProcessI2cChannelTransaction, args, 0, read ? data : ByteView());
  // ucStatus shares its byte with ucRegIndex: the table writes the outcome there.
  if (result != AtomCall::Ok || args.get8(P::kUcStatus) != atom::def::kHwAssistedI2cStatusSuccess) [[unlikely]] {
    last_error_ = result;
    ++failed_;
    return false;
  }
  return true;
}

bool AmdRadeonAtomI2c::transfer(ArrayView<Message> messages) {
  kernel::ScopedMutex guard(lock_);
  if (messages.size() == 0) [[unlikely]] return false;
  for (const Message& m : messages)
    if (m.address > 0x7f) [[unlikely]] return false;
  if (messages.size() == 1 && messages[0].data.size() == 0) return chunk(messages[0].address, false, ByteView());
  for (const Message& m : messages) {
    const uint64_t limit = m.read ? kMaxRead : kMaxWrite;
    for (uint64_t at = 0; at < m.data.size();) {
      const uint64_t left = m.data.size() - at;
      const uint64_t n = left < limit ? left : limit;
      if (!chunk(m.address, m.read, m.data.subview(Slice(at, n)))) [[unlikely]] return false;
      at += n;
    }
  }
  return true;
}

}  // namespace hardware::amd_radeon
