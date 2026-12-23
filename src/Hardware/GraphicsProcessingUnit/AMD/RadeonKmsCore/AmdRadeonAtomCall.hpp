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

// Calling ATOM command tables from the Radeon display code (docs/Hardware/AMD/RadeonKmsCore.md 12.5): tables are called by index
// through the master command table, their arguments are little-endian byte-packed structures (AmdRadeonAtomParams.hpp, generated from
// the AtomBios companions), and the (frev, crev) of the table's header selects the structure variant. The interpreter is the existing
// hardware::AtomBios; it keeps one set of interpreter registers and one scratch memory, so every run, and the scratch reads that belong
// to it, happen under one lock (AmdRadeonAtomRunner::mutex(), which an AmdAux user of the same BIOS must hold too).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

enum class AtomCall : uint8_t {
  Ok,
  NoTable,           // the BIOS has no such command table
  UnknownRevision,   // the table's revision has no argument form here (nothing was run)
  Failed,            // the interpreter stopped with an error, or the table reported a failure
  BadArgument,       // a field outside the structure, a value that does not fit its field, or a scratch read outside the scratch
  NotApplicable,     // the call does not exist on this chip (nothing was run)
};
const char* atom_call_name(AtomCall call);

// One parameter space: zeroed, at most kMaxBytes, fields written at their byte offsets. A field that does not lie inside the structure
// marks the block bad (the runner then refuses it), so a wrong offset can never write past it.
class AtomArgs {
 public:
  static constexpr uint32_t kMaxBytes = 64;
  explicit AtomArgs(uint32_t size) : size_(size <= kMaxBytes ? size : kMaxBytes), bad_(size > kMaxBytes) {}

  void put8(uint32_t offset, uint32_t value) { put(offset, 1, value); }
  void put16(uint32_t offset, uint32_t value) { put(offset, 2, value); }
  void put32(uint32_t offset, uint32_t value) { put(offset, 4, value); }
  // Bits of the byte at `offset` (a bit-field of a configuration byte): (value << shift) & mask is or-ed in.
  void put_bits(uint32_t offset, uint32_t shift, uint32_t mask, uint32_t value);
  uint32_t get8(uint32_t offset) const { return get(offset, 1); }
  uint32_t get16(uint32_t offset) const { return get(offset, 2); }
  uint32_t get32(uint32_t offset) const { return get(offset, 4); }

  uint32_t size() const { return size_; }
  bool bad() const { return bad_; }
  ConstByteView view() const { return ConstByteView(bytes_, size_); }
  // The whole kMaxBytes space (the runner hands it to the interpreter as dwords, so a table that uses more of its parameter space
  // than the structure names reads zeros).
  ByteView space() { return ByteView(bytes_, kMaxBytes); }

 private:
  void put(uint32_t offset, uint32_t width, uint32_t value);
  uint32_t get(uint32_t offset, uint32_t width) const;

  uint8_t bytes_[kMaxBytes] = {};
  uint32_t size_;
  bool bad_;
};

// What the display code needs of the interpreter. AmdRadeonAtomRunner is the real one; tests use a recording fake.
class IAmdRadeonAtomRunner {
 public:
  // The header revisions of command table `index`; false when the BIOS has no such table.
  [[nodiscard]] virtual bool table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) = 0;
  // Runs table `index` with `args` as its parameter space (what the table writes back lands in `args`), then copies
  // `scratch_out.size()` bytes of the scratch memory from byte `scratch_offset` (under the same lock).
  [[nodiscard]] virtual AtomCall run(uint32_t index, AtomArgs& args, uint32_t scratch_offset, ByteView scratch_out) = 0;
  [[nodiscard]] AtomCall run(uint32_t index, AtomArgs& args) { return run(index, args, 0, ByteView()); }

 protected:
  IAmdRadeonAtomRunner() = default;
  ~IAmdRadeonAtomRunner() = default;
};

class AmdRadeonAtomRunner final : public IAmdRadeonAtomRunner {
 public:
  explicit AmdRadeonAtomRunner(AtomBios& bios) : bios_(bios) {}
  bool table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) override;
  AtomCall run(uint32_t index, AtomArgs& args, uint32_t scratch_offset, ByteView scratch_out) override;
  using IAmdRadeonAtomRunner::run;
  // The lock around the interpreter, for other users of the same AtomBios (AmdAux).
  kernel::Mutex& mutex() { return lock_; }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }

 private:
  AtomBios& bios_;
  kernel::Mutex lock_;
  uint32_t failures_ = 0;
};

// The table's revision, or false (NoTable) when it is missing.
struct AtomRevision {
  uint8_t frev = 0, crev = 0;
};
[[nodiscard]] AtomCall atom_revision(IAmdRadeonAtomRunner& runner, uint32_t index, AtomRevision* out);

}  // namespace hardware::amd_radeon
