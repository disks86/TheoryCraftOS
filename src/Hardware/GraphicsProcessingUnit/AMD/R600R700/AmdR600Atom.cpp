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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Atom.hpp"

namespace hardware::amd_r600 {

uint32_t AmdR600AtomHost::read_register(uint32_t index) {
  if (index > kMaxRegisterIndex) [[unlikely]] {
    __atomic_add_fetch(&out_of_range_, 1, __ATOMIC_RELAXED);
    return 0;
  }
  return mmio_.read(index * 4);
}

void AmdR600AtomHost::write_register(uint32_t index, uint32_t value) {
  if (index > kMaxRegisterIndex) [[unlikely]] {
    __atomic_add_fetch(&out_of_range_, 1, __ATOMIC_RELAXED);
    return;
  }
  mmio_.write(index * 4, value);
}

// R600 and later have no PLL operand space (the PLL registers moved into MMIO): the interpreter counts the access (AtomBios.md 6.1).
bool AmdR600AtomHost::read_pll(uint8_t, uint32_t*) { return false; }
bool AmdR600AtomHost::write_pll(uint8_t, uint32_t) { return false; }

bool AmdR600AtomHost::read_mc(uint8_t index, uint32_t* value) {
  if (!indexed_mc()) return false;   // the MC registers are plain MMIO on the other chips (6.4)
  *value = mmio_.mc_read(index);
  return true;
}

bool AmdR600AtomHost::write_mc(uint8_t index, uint32_t value) {
  if (!indexed_mc()) return false;
  mmio_.mc_write(index, value);
  return true;
}

bool AmdR600AtomHost::indexed_mc() const {
  const AmdR600Chip& chip = mmio_.chip();
  return chip.igp() && (chip.is(Family::RS780) || chip.is(Family::RS880));
}

bool AmdR600AtomHost::config_access(uint32_t offset, uint8_t bytes) const {
  if (!pci_) return false;
  const bool width_ok = bytes == 1 || bytes == 2 || bytes == 4;
  // Naturally aligned and inside the header: a sub-dword access never straddles two dwords.
  return width_ok && (offset & (bytes - 1u)) == 0 && offset < kConfigBytes && bytes <= kConfigBytes - offset;
}

bool AmdR600AtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  if (!config_access(offset, bytes)) [[unlikely]] return false;
  const uint32_t dword = pci_->read32(address_, static_cast<uint16_t>(offset & ~3u));
  const uint32_t shift = (offset & 3u) * 8;
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : ((1u << (bytes * 8)) - 1u);
  *value = (dword >> shift) & mask;
  return true;
}

bool AmdR600AtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (!config_access(offset, bytes)) [[unlikely]] return false;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~3u);
  uint32_t dword = value;
  if (bytes != 4) {
    const uint32_t shift = (offset & 3u) * 8;
    const uint32_t mask = ((1u << (bytes * 8)) - 1u) << shift;
    dword = (pci_->read32(address_, aligned) & ~mask) | ((value << shift) & mask);
  }
  pci_->write32(address_, aligned, dword);
  return true;
}

bool AmdR600AtomRunner::table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) {
  const amd_atom::AtomTable table = image_.command_table(index);
  if (!table.present()) return false;
  if (frev) *frev = table.frev;
  if (crev) *crev = table.crev;
  return true;
}

amd_radeon::AtomCall AmdR600AtomRunner::run(uint32_t index, amd_radeon::AtomArgs& args, uint32_t scratch_offset, ByteView scratch_out) {
  if (args.bad()) [[unlikely]] return amd_radeon::AtomCall::BadArgument;
  if (!image_.command_table(index).present()) [[unlikely]] return amd_radeon::AtomCall::NoTable;
  // The parameter space as the interpreter takes it: little-endian dwords (8.7).
  constexpr uint32_t kWords = amd_radeon::AtomArgs::kMaxBytes / 4;
  uint32_t words[kWords] = {};
  ByteView space = args.space();
  for (uint32_t w = 0; w < kWords; ++w)
    for (uint32_t b = 0; b < 4; ++b) words[w] |= uint32_t{space[w * 4 + b]} << (8 * b);
  amd_atom::AmdAtomInterpreter::Session session(interpreter_);
  const ByteView scratch = session.scratch();
  if (scratch_offset > scratch.size() || scratch_out.size() > scratch.size() - scratch_offset) [[unlikely]] {
    return amd_radeon::AtomCall::BadArgument;
  }
  const amd_atom::AtomRun result = session.execute(index, ArrayView<uint32_t>(words, kWords));
  for (uint32_t w = 0; w < kWords; ++w)
    for (uint32_t b = 0; b < 4; ++b) space[w * 4 + b] = static_cast<uint8_t>(words[w] >> (8 * b));
  if (!result.ok()) [[unlikely]] {
    __atomic_add_fetch(&failures_, 1, __ATOMIC_RELAXED);
    kernel::ScopedMutex guard(failure_lock_);
    last_failure_ = result;
    return result.error == amd_atom::AtomError::TableMissing ? amd_radeon::AtomCall::NoTable : amd_radeon::AtomCall::Failed;
  }
  (void)scratch_out.copy_from(ConstByteView(scratch.subview(scratch_offset, scratch_out.size())));
  return amd_radeon::AtomCall::Ok;
}

amd_atom::AtomRun AmdR600AtomRunner::last_failure() const {
  kernel::ScopedMutex guard(failure_lock_);
  return last_failure_;
}

}  // namespace hardware::amd_r600
