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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"

namespace hardware::amd_radeon {

const char* atom_call_name(AtomCall call) {
  switch (call) {
    case AtomCall::Ok: return "ok";
    case AtomCall::NoTable: return "no table";
    case AtomCall::UnknownRevision: return "unknown table revision";
    case AtomCall::Failed: return "failed";
    case AtomCall::BadArgument: return "bad argument";
    case AtomCall::NotApplicable: return "not applicable";
  }
  return "?";
}

void AtomArgs::put(uint32_t offset, uint32_t width, uint32_t value) {
  // A value wider than its field would be silently cut: refuse it like a field outside the structure.
  const bool fits = width >= 4 || (value >> (width * 8)) == 0;
  if (offset > size_ || width > size_ - offset || !fits) [[unlikely]] {
    bad_ = true;
    return;
  }
  for (uint32_t i = 0; i < width; ++i) bytes_[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

void AtomArgs::put_bits(uint32_t offset, uint32_t shift, uint32_t mask, uint32_t value) {
  if (offset >= size_ || shift > 7 || mask > 0xff || ((value << shift) & ~mask) != 0) [[unlikely]] {
    bad_ = true;
    return;
  }
  bytes_[offset] = static_cast<uint8_t>(bytes_[offset] | ((value << shift) & mask));
}

uint32_t AtomArgs::get(uint32_t offset, uint32_t width) const {
  if (offset > size_ || width > size_ - offset) [[unlikely]] return 0;
  uint32_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= uint32_t{bytes_[offset + i]} << (8 * i);
  return value;
}

bool AmdRadeonAtomRunner::table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) {
  kernel::ScopedMutex guard(lock_);
  return bios_.cmd_table_header(index, frev, crev);
}

AtomCall AmdRadeonAtomRunner::run(uint32_t index, AtomArgs& args, uint32_t scratch_offset, ByteView scratch_out) {
  if (args.bad()) [[unlikely]] return AtomCall::BadArgument;
  kernel::ScopedMutex guard(lock_);
  const uint64_t scratch_bytes = bios_.scratch_bytes();
  if (scratch_offset > scratch_bytes || scratch_out.size() > scratch_bytes - scratch_offset) [[unlikely]] return AtomCall::BadArgument;
  if (!bios_.cmd_table_header(index, nullptr, nullptr)) [[unlikely]] return AtomCall::NoTable;
  // The parameter space as the interpreter takes it: little-endian dwords.
  constexpr uint32_t kWords = AtomArgs::kMaxBytes / 4;
  uint32_t words[kWords] = {};
  ByteView space = args.space();
  for (uint32_t w = 0; w < kWords; ++w)
    for (uint32_t b = 0; b < 4; ++b) words[w] |= uint32_t{space[w * 4 + b]} << (8 * b);
  const AtomBios::Status status = bios_.execute_table(index, ArrayView<uint32_t>(words, kWords));
  for (uint32_t w = 0; w < kWords; ++w)
    for (uint32_t b = 0; b < 4; ++b) space[w * 4 + b] = static_cast<uint8_t>(words[w] >> (8 * b));
  if (status != AtomBios::Status::Ok) [[unlikely]] {
    __atomic_add_fetch(&failures_, 1, __ATOMIC_RELAXED);
    return status == AtomBios::Status::NoTable ? AtomCall::NoTable : AtomCall::Failed;
  }
  for (uint64_t i = 0; i < scratch_out.size(); ++i) {
    const uint64_t at = scratch_offset + i;
    scratch_out[i] = static_cast<uint8_t>(bios_.scratch_word(static_cast<uint32_t>(at / 4)) >> ((at % 4) * 8));
  }
  return AtomCall::Ok;
}

AtomCall atom_revision(IAmdRadeonAtomRunner& runner, uint32_t index, AtomRevision* out) {
  AtomRevision r;
  if (!runner.table_revision(index, &r.frev, &r.crev)) [[unlikely]] return AtomCall::NoTable;
  *out = r;
  return AtomCall::Ok;
}

}  // namespace hardware::amd_radeon
