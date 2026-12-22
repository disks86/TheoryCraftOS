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

// The older register interfaces of the tree seen as an IRegisterSpace, and an IRegisterSpace seen as each of them. A unit that reuses existing vendor code
// (the Intel engine code takes an intel_gt::IRegisterBank, Nvkm an nv::INvRegisters, the NPU drivers an INpuRegisters) builds the adapter over its own
// space, so one register model serves the new code and the old in the same test. Nothing in the existing code changes.
#pragma once
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/IntelRegisterBank.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvRegisters.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuHw.hpp"

namespace hardware::driver {

// --- An IRegisterSpace handed to existing code.

class IntelRegisterBankOver final : public intel_gt::IRegisterBank {
 public:
  explicit IntelRegisterBankOver(IRegisterSpace& space) : space_(space) {}
  uint32_t read32(uint64_t offset) override { return space_.read32(offset); }
  void write32(uint64_t offset, uint32_t value) override { space_.write32(offset, value); }

 private:
  IRegisterSpace& space_;
};

// (An access past the end reads all-ones and is dropped, as MmioNvRegisters does: nouveau's tables name registers some chips do not have.)
class NvRegistersOver final : public nv::INvRegisters {
 public:
  NvRegistersOver(IRegisterSpace& space, ITimeSource* time) : space_(space), time_(time) {}
  uint32_t read32(uint32_t offset) override { return offset + 4ull <= space_.length() ? space_.read32(offset) : 0xFFFFFFFFu; }
  void write32(uint32_t offset, uint32_t value) override {
    if (offset + 4ull <= space_.length()) space_.write32(offset, value);
  }
  void delay_us(uint32_t us) override {
    if (time_) time_->delay_us(us);
  }

 private:
  IRegisterSpace& space_;
  ITimeSource* time_;
};

class NpuRegistersOver final : public INpuRegisters {
 public:
  explicit NpuRegistersOver(IRegisterSpace& space) : space_(space) {}
  uint32_t read32(uint64_t offset) override { return space_.read32(offset); }
  void write32(uint64_t offset, uint32_t value) override { space_.write32(offset, value); }
  void write64(uint64_t offset, uint64_t value) override { space_.write64(offset, value); }

 private:
  IRegisterSpace& space_;
};

// --- Existing code's registers handed to a unit. They have 32-bit accesses only (and INpuRegisters a 64-bit write): other widths answer all-ones and are dropped.

class RegisterSpaceOverIntelBank final : public IRegisterSpace {
 public:
  RegisterSpaceOverIntelBank(intel_gt::IRegisterBank& bank, uint64_t length) : bank_(bank), length_(length) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return bytes == 4 ? bank_.read32(offset) : ~uint64_t{0}; }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4) bank_.write32(offset, static_cast<uint32_t>(value));
  }
  uint64_t length() const override { return length_; }

 private:
  intel_gt::IRegisterBank& bank_;
  uint64_t length_;
};

class RegisterSpaceOverNv final : public IRegisterSpace {
 public:
  RegisterSpaceOverNv(nv::INvRegisters& registers, uint64_t length) : registers_(registers), length_(length) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return bytes == 4 && offset <= 0xFFFFFFFFu ? registers_.read32(static_cast<uint32_t>(offset)) : ~uint64_t{0}; }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4 && offset <= 0xFFFFFFFFu) registers_.write32(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
  }
  uint64_t length() const override { return length_; }

 private:
  nv::INvRegisters& registers_;
  uint64_t length_;
};

class RegisterSpaceOverNpu final : public IRegisterSpace {
 public:
  RegisterSpaceOverNpu(INpuRegisters& registers, uint64_t length) : registers_(registers), length_(length) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return bytes == 4 ? registers_.read32(offset) : ~uint64_t{0}; }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4) registers_.write32(offset, static_cast<uint32_t>(value));
    else if (bytes == 8) registers_.write64(offset, value);
  }
  uint64_t length() const override { return length_; }

 private:
  INpuRegisters& registers_;
  uint64_t length_;
};

}  // namespace hardware::driver
