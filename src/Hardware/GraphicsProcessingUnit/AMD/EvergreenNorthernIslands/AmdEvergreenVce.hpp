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

// VCE on Aruba (docs/Hardware/AMD/EvergreenNorthernIslands.md 13.2): VCE 1.0 with two rings, driven through RadeonKmsCore's
// AmdRadeonVce (firmware placement and signature check, the windows, the start, the ring test), AmdRadeonVcePackets (the ring
// commands) and vce_ib_test (a session create and destroy on each ring). This object owns the engine, both rings with their fence
// slots in the write-back page (10.1: 3072 + 4 x ring) and their packets; the device gives it the firmware buffer in its VRAM window,
// the ring memory mapped in the GTT, and the encode clock (ECCLK, set before start()).
//
// The header names no RadeonKmsCore VCE type: RadeonKmsCore's AmdRadeonVce.hpp and AmdRadeonFirmware.hpp both declare a `VceVersion`
// (integration request R4 in the status file), and the device includes the second through the UVD code. Only this unit's .cpp
// includes the VCE headers.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_radeon {
class AmdRadeonVce;
class AmdRadeonVcePackets;
class AmdRadeonRing;
class IAmdRadeonRingHardware;
class AmdRadeonFenceRing;
class AmdRadeonScheduler;
class AmdRadeonIbPool;
class AmdRadeonRegisterAccess;
}  // namespace hardware::amd_radeon

namespace hardware::amd_evergreen {

class AmdEvergreenFenceSource;
class AmdEvergreenRingPackets;

// RadeonKmsCore's VceEngineStatus, value for value (checked in the .cpp).
enum class VceState : uint8_t {
  Ok,
  Unsupported,
  BadBuffer,
  BadFirmware,
  NoSignature,
  SignatureTimedOut,
  SignatureRejected,
  BadRing,
  NotResponding,
  RingTestFailed,
  NoRoom,
  TimedOut,
  Failed,
};
const char* vce_state_name(VceState state);

class AmdEvergreenVce {
 public:
  static constexpr uint32_t kRings = 2;
  static constexpr uint32_t kRingAlignWords = 16;   // commands padded to 16 words with NO_OP (RadeonKmsCore.md 13.2)
  static constexpr uint32_t kEncodeEvclk = 53300, kEncodeEcclk = 40000;   // 10 kHz units, while VCE is in use (13.2)

  // `file`: the VCE firmware image (RadeonKmsCore.md 8.2); it must stay valid while this object lives.
  AmdEvergreenVce(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access, driver::ITimeSource& time,
                  ConstByteView file);
  ~AmdEvergreenVce();
  AmdEvergreenVce(const AmdEvergreenVce&) = delete;
  AmdEvergreenVce& operator=(const AmdEvergreenVce&) = delete;

  // False when the engine could not be created (allocation).
  bool valid() const;
  // The firmware buffer the windows need (0: the chip has no VCE).
  uint64_t buffer_bytes() const;
  // The pinned VRAM buffer (page aligned, below 2^40).
  [[nodiscard]] VceState set_buffer(ByteView cpu, uint64_t address);
  // Ring `n` (0: VCE1, 1: VCE2): its memory, mapped at MC address `address`; the write-back page and its MC address (the fence slot).
  [[nodiscard]] VceState create_ring(uint32_t n, ArrayView<uint32_t> memory, uint64_t address, ArrayView<uint32_t> writeback,
                                     uint64_t writeback_address);
  // The start-up: both rings emptied, the packets handed to `packets`, RadeonKmsCore's bring-up (resume, start, ring tests), then
  // medium-grain clock gating on (Aruba's only clock-gating flag). On failure the packets are taken back.
  [[nodiscard]] VceState start(AmdEvergreenRingPackets& packets);
  // Both rings attached to `scheduler` and the IB test run on each.
  [[nodiscard]] VceState test(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool);
  // The rings detached, outstanding fences completed as failed, the packets taken back (either pointer may be null).
  void halt(amd_radeon::AmdRadeonScheduler* scheduler, AmdEvergreenRingPackets* packets);
  void process_fences();
  // Waits up to `timeout_us` for each attached ring's last fence.
  void wait_fences(uint64_t timeout_us);
  // Medium-grain clock gating of the block (off while VCE encodes; the Trinity DPM drives it through the device). Nothing without the
  // engine.
  void set_mgcg(bool enable);
  bool started() const { return started_; }
  amd_radeon::AmdRadeonVce* engine() { return engine_.get(); }
  uint32_t key_select() const;

 private:
  struct VceRing {
    UniquePointer<amd_radeon::IAmdRadeonRingHardware> pointers;
    UniquePointer<amd_radeon::AmdRadeonRing> ring;
    UniquePointer<AmdEvergreenFenceSource> source;
    UniquePointer<amd_radeon::AmdRadeonFenceRing> fences;
    UniquePointer<amd_radeon::AmdRadeonVcePackets> packets;
    uint64_t address = 0;
    bool attached = false;
  };

  allocators::IAllocator& allocator_;
  amd_radeon::AmdRadeonRegisterAccess& access_;
  driver::ITimeSource& time_;
  UniquePointer<amd_radeon::AmdRadeonVce> engine_;
  VceRing rings_[kRings];
  bool started_ = false;
};

}  // namespace hardware::amd_evergreen
