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

// A made-up VCE block for the Radeon core's VCE code (RadeonKmsCore/AmdRadeonVce): the registers of docs/Hardware/AMD/RadeonKmsCore.md
// 13.2 in a RegisterModel, a firmware signature check (FW_REG_STATUS reports done, and pass when the key selector written to
// LMI_FW_START_KEYSEL is the expected one, after a number of reads), a VCPU that reports loaded after a number of VCE_STATUS reads (or
// never), and two rings whose read pointer follows the write pointer when the block is running (or stays put).
//
// Assumptions of this model: the signature check always finishes within the polls unless `fw_done_after` is set past them; the rings
// do not execute their commands (only the END ring test and the start sequence are modelled).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVce.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using namespace hardware::amd_radeon;

class FakeAmdRadeonVce {
 public:
  static constexpr uint64_t kBufferAddress = 0x8000'1000ull;   // above 2 GiB: the 0x7fffffff mask shows
  static constexpr uint64_t kRing1Address = 0x0010'0000ull, kRing2Address = 0x0010'1000ull;
  static constexpr uint32_t kRingWords = 1024;

  explicit FakeAmdRadeonVce(const AmdRadeonChip& chip)
      : mmio("vce", 0x40000), access(mmio, chip, time), ring1_hw(access, false), ring2_hw(access, true), ring1(ring1_hw), ring2(ring2_hw),
        ring1_memory(kRingWords, 0), ring2_memory(kRingWords, 0) {
    namespace s = reg::sid;
    mmio.define(s::kVceStatus).on_read([this](uint64_t value) -> uint64_t {
      ++status_reads;
      const bool loaded = vcpu_loads && status_reads > loaded_after_reads;
      return (value & ~uint64_t{2}) | (loaded ? 2 : 0);
    });
    mmio.define(s::kVceFwRegStatus).on_read([this](uint64_t) -> uint64_t {
      ++fw_reads;
      if (fw_reads <= fw_done_after) return s::kVceFwRegStatusBusy;
      const bool pass = mmio.peek(s::kVceLmiFwStartKeysel) == expected_key;
      const bool busy = fw_reads <= fw_done_after + busy_after_done;
      return s::kVceFwRegStatusDone | (pass ? s::kVceFwRegStatusPass : 0) | (busy ? s::kVceFwRegStatusBusy : 0);
    });
    mmio.define(s::kVceRbWptr).on_write([this](uint64_t value) { if (rings_run) mmio.poke(s::kVceRbRptr, value); });
    mmio.define(s::kVceRbWptr2).on_write([this](uint64_t value) { if (rings_run) mmio.poke(s::kVceRbRptr2, value); });
  }

  bool init_rings() {
    return ring1.init(ArrayView<uint32_t>(ring1_memory.data(), ring1_memory.size()), reg::sid::kVceCmdNoOp, 16) &&
           ring2.init(ArrayView<uint32_t>(ring2_memory.data(), ring2_memory.size()), reg::sid::kVceCmdNoOp, 16);
  }
  VceRingSetup setup1() { return {&ring1, kRing1Address}; }
  VceRingSetup setup2() { return {&ring2, kRing2Address}; }

  RegisterModel mmio;
  FakeDriverTime time;
  AmdRadeonRegisterAccess access;
  AmdRadeonVceRingHardware ring1_hw, ring2_hw;
  AmdRadeonRing ring1, ring2;
  std::vector<uint32_t> ring1_memory, ring2_memory;

  // Behaviour.
  bool vcpu_loads = true;
  uint32_t loaded_after_reads = 3;
  uint32_t expected_key = 0;
  uint32_t fw_done_after = 2;       // FW_REG_STATUS reads before done
  uint32_t busy_after_done = 1;     // reads after done that still show busy
  bool rings_run = true;
  // Counters.
  uint32_t status_reads = 0, fw_reads = 0;
};

}  // namespace drivertest
