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

// A packet builder over an IntelMemCommandWriter for the unit's batches: begin<Command>() starts a generated packet (IntelSklPackets.hpp)
// and the set calls fill its fields. The first failure is kept (NoSpace from the writer, BadArgument for a value that does not fit its
// field or an unaligned address) and every later call does nothing, so a batch is written as straight-line code and checked once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_skl {

class PacketBuilder {
 public:
  explicit PacketBuilder(intel_mem::IntelMemCommandWriter& w) : w_(w) {}

  template <typename Command>
  bool begin(uint32_t dwords = Command::kDwords) {
    if (status_ != intel_mem::MemStatus::Ok) return false;
    status_ = begin_packet<Command>(w_, &packet_, dwords);
    return status_ == intel_mem::MemStatus::Ok;
  }
  // A packet left as its zeroed body (every enable bit clear: the stage or feature is disabled).
  template <typename Command>
  void zero(uint32_t dwords = Command::kDwords) { (void)begin<Command>(dwords); }

  void set(packet::Field f, uint64_t value) {
    if (status_ == intel_mem::MemStatus::Ok && !packet_set(packet_, f, value)) [[unlikely]] status_ = intel_mem::MemStatus::BadArgument;
  }
  // An address or offset field: the bits below the field's start are implied zero (Commands companion, preamble).
  void set_address(packet::Field f, uint64_t address) {
    const uint64_t low = (uint64_t{1} << f.shift) - 1;
    if ((address & low) != 0) [[unlikely]] {
      if (status_ == intel_mem::MemStatus::Ok) status_ = intel_mem::MemStatus::BadArgument;
      return;
    }
    set(f, address >> f.shift);
  }
  // A member of element `index` of a group of the current packet.
  void set_member(packet::Group group, uint32_t index, packet::Field member, uint64_t value) {
    packet::Field f{};
    if (status_ == intel_mem::MemStatus::Ok && !group_field(group, index, member, &f)) [[unlikely]] {
      status_ = intel_mem::MemStatus::BadArgument;
      return;
    }
    set(f, value);
  }
  // The result of a helper that writes into the same writer (pipe_control, load_register_imm, ...).
  void raw(intel_mem::MemStatus status) {
    if (status_ == intel_mem::MemStatus::Ok) status_ = status;
  }
  bool ok() const { return status_ == intel_mem::MemStatus::Ok; }

  intel_mem::MemStatus status() const { return status_; }
  intel_mem::IntelMemCommandWriter& writer() { return w_; }

 private:
  intel_mem::IntelMemCommandWriter& w_;
  ArrayView<uint32_t> packet_;
  intel_mem::MemStatus status_ = intel_mem::MemStatus::Ok;
};

}  // namespace hardware::intel_skl
