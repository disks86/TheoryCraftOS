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

// A made-up UVD block for the Radeon core's UVD code (RadeonKmsCore/AmdRadeonUvd): the register file of docs/Hardware/AMD/
// RadeonKmsCore.md 13.1 in a RegisterModel, a VCPU that reports running (or never, or after some reads), and a ring controller that
// executes the type-0 register writes of the ring when the write pointer is written: UVD_CONTEXT_ID, the semaphore registers, an IB
// (its DATA0/DATA1/CMD writes hand a message to the VCPU, which reads it from the firmware buffer and logs it), and the fence
// (CMD 0 in the ring stores the sequence number in the fence slot, CMD 2 counts a trap).
//
// Assumptions of this model: the ring and the IB pool live below 4 GiB (the IB base register takes the low 32 bits); the fence slot is
// one dword the model owns; a fence's address is compared with the one the test gave.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using namespace hardware::amd_radeon;

class FakeAmdRadeonUvd final : public AmdRadeonFenceRing::ISource {
 public:
  static constexpr uint64_t kFirmwareAddress = 0x10000000ull;   // a 256 MiB segment of its own
  static constexpr uint64_t kRingAddress = 0x00100000ull;
  static constexpr uint64_t kPoolAddress = 0x00200000ull;
  static constexpr uint64_t kFenceAddress = 0x00300c18ull;
  static constexpr uint32_t kRingWords = 1024;

  explicit FakeAmdRadeonUvd(const AmdRadeonChip& chip, uint32_t firmware_bytes = 0x1000)
      : mmio("uvd", 0x40000), access(mmio, chip, time), ring_hw(access), ring(ring_hw), fences(*this), ring_memory(kRingWords, 0),
        pool_memory(ib_pool::kBytes / 4, 0), firmware_image(firmware_bytes, 0) {
    for (uint32_t i = 0; i < firmware_bytes; ++i) firmware_image[i] = static_cast<uint8_t>(i * 7 + 3);
    namespace r = reg::r600d;
    mmio.define(r::kUvdStatus).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      ++status_reads;
      return vcpu_running && status_reads > vcpu_after_reads ? 2 : 0;
    });
    mmio.define(r::kUvdRbcRbWptr).on_write([this](uint64_t value) { run(static_cast<uint32_t>(value)); });
  }

  bool init_ring() { return ring.init(ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), uvd_packet::kNop, 16); }
  void set_firmware(UvdFirmware* firmware) {
    firmware->image = ConstByteView(firmware_image.data(), firmware_image.size());
  }
  void make_buffer(uint64_t bytes) { buffer.assign(bytes, 0xee); }
  ByteView buffer_view() { return ByteView(buffer.data(), buffer.size()); }

  // AmdRadeonFenceRing::ISource
  uint32_t read_fence_slot() override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return fence_slot;
  }
  bool locked_up() override { return false; }

  std::vector<std::string> messages() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return message_log;
  }
  uint32_t trap_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return traps;
  }

  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  AmdRadeonUvdRingHardware ring_hw;
  AmdRadeonRing ring;
  AmdRadeonFenceRing fences;
  std::vector<uint32_t> ring_memory;
  std::vector<uint32_t> pool_memory;
  std::vector<uint8_t> firmware_image;
  std::vector<uint8_t> buffer;   // the firmware buffer (CPU side)
  bool vcpu_running = true;
  uint32_t vcpu_after_reads = 0;
  bool executes = true;          // false: the ring controller never fetches (ring test fails)
  bool drop_fences = false;      // fences are not written (an IB that never completes)
  uint32_t status_reads = 0;

 private:
  uint32_t word_at(uint64_t gpu_address) {
    if (gpu_address >= kPoolAddress && gpu_address - kPoolAddress < pool_memory.size() * 4) return pool_memory[(gpu_address - kPoolAddress) / 4];
    return 0xffffffffu;
  }
  // One register write of the ring or of an IB.
  void execute(uint32_t reg, uint32_t value, bool in_ib) {
    namespace r = reg::r600d;
    if (reg == r::kUvdGpcomVcpuData0) data0_ = value;
    else if (reg == r::kUvdGpcomVcpuData1) data1_ = value;
    else if (reg == r::kUvdContextId) context_ = value;
    if (reg == r::kUvdGpcomVcpuCmd) {
      if (value == 2) ++traps;
      if (value == 0 && in_ib) {
        const uint64_t address = uint64_t{data1_} << 32 | data0_;
        std::string line = "bad message";
        if (address >= kFirmwareAddress && address - kFirmwareAddress + 12 <= buffer.size()) {
          const uint8_t* m = buffer.data() + (address - kFirmwareAddress);
          const auto w = [&](uint32_t i) { return uint32_t(m[4 * i]) | uint32_t(m[4 * i + 1]) << 8 | uint32_t(m[4 * i + 2]) << 16 | uint32_t(m[4 * i + 3]) << 24; };
          line = std::string(w(1) == 0 ? "create " : w(1) == 2 ? "destroy " : "type? ") + std::to_string(w(2));
        }
        message_log.push_back(line);
      } else if (value == 0) {
        const bool v10 = uvd_version(access.chip()) == UvdVersion::V1_0;
        const uint64_t address = v10 ? data0_ : (uint64_t{data1_} << 32 | data0_);
        const uint32_t seq = v10 ? data1_ : context_;
        if (address == (v10 ? (kFenceAddress & 0xffffffffu) : kFenceAddress) && !drop_fences) fence_slot = seq;
      }
    }
    if (reg == r::kUvdRbcIbSize && in_ib == false) {
      const uint64_t base = ib_base_;
      for (uint32_t i = 0; i + 1 < value; i += 2) {
        const uint32_t header = word_at(base + 4ull * i);
        execute((header & 0xffff) << 2, word_at(base + 4ull * (i + 1)), true);
      }
    }
    if (reg == r::kUvdRbcIbBase) ib_base_ = value;
    mmio.poke(reg, value);
  }
  void run(uint32_t wptr) {
    bool ran = false;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      if (!executes) return;
      const uint32_t mask = kRingWords - 1;
      while (rptr_ != (wptr & mask)) {
        const uint32_t header = ring_memory[rptr_];
        const uint32_t value = ring_memory[(rptr_ + 1) & mask];
        execute((header & 0xffff) << 2, value, false);
        rptr_ = (rptr_ + 2) & mask;
        ran = true;
      }
      mmio.poke(reg::r600d::kUvdRbcRbRptr, rptr_);
    }
    if (ran) (void)fences.process();
  }

  std::recursive_mutex mutex_;
  uint32_t rptr_ = 0, data0_ = 0, data1_ = 0, context_ = 0, ib_base_ = 0;
  uint32_t fence_slot = 0;
  uint32_t traps = 0;
  std::vector<std::string> message_log;
};

}  // namespace drivertest
