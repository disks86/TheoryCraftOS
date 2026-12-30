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

// The UVD block as the sequence driver of an R600/R700 sees it (docs/Hardware/AMD/R600R700.md 7.2 steps 8, 12 and 13, 13.1): the status
// values, the ring constants, and the interface AmdR600UvdEngine (AmdR600Uvd.hpp) implements.
//
// Why an interface: RadeonKmsCore's AmdRadeonUvd.hpp (through AmdRadeonFirmware.hpp, struct VceVersion) and its AmdRadeonPowerCycle.hpp
// (through AmdRadeonVce.hpp, enum class VceVersion), which AmdR600Reset.hpp needs, cannot be included in one translation unit (status
// file, integration request). The sequence driver includes this header only; the engine lives in its own file.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

enum class AmdR600UvdStatus : uint8_t {
  Ok,
  Absent,          // the chip has no UVD (R600, the RS780/RS880 ids of 1.2)
  NoFirmware,      // the chip's UVD file is missing
  BadFirmware,     // the file is too short to be UVD firmware (RadeonKmsCore select_uvd_firmware)
  NotFetched,      // a step before fetch()
  BadBuffer,       // set_memory(): the buffer is too small, misaligned, above 40 bits or crosses a 256 MiB boundary
  BadRing,         // set_memory(): the ring is not 4 KiB of words at a 256-byte aligned address below 40 bits
  NoMemory,        // a step before set_memory()
  NotResponding,   // 13.1 start step 10: the VCPU did not report running after 10 rounds
  ClockFailed,     // the UVD clocks could not be set (13.1 start step 1, step 13)
  RingTestFailed,  // the ring did not write UVD_CONTEXT_ID
  IbTestFailed,    // a kernel message did not complete
  NotStarted,      // ib_test() before start()
  DeviceLost,      // a register read all-ones during the copy check
};
const char* uvd_status_name(AmdR600UvdStatus status);

// The UVD ring: 4 KiB (the document gives no size; status file) of 16-word aligned submissions (RadeonKmsCore 10.2).
inline constexpr uint64_t kUvdRingBytes = 4096;
inline constexpr uint32_t kUvdRingAlignWords = 16;
inline constexpr uint64_t kUvdMessageTimeoutUs = 1'000'000;   // RadeonKmsCore 13.1: a kernel message waits 1 s
inline constexpr uint32_t kUvdTestHandle = 1;

// The UVD clocks, VCLK and DCLK in 10 kHz units (both 0: the UPLL asleep). The same call as RadeonKmsCore's IAmdRadeonUvdClocks, which
// cannot be named here (above); AmdR600UvdClocks (AmdR600Clocks.hpp) implements both.
class IAmdR600UvdClocks {
 public:
  [[nodiscard]] virtual bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) = 0;

 protected:
  IAmdR600UvdClocks() = default;
  ~IAmdR600UvdClocks() = default;
};

// What AmdR600UvdEngine offers; the comments of AmdR600Uvd.hpp describe each call.
class IAmdR600UvdBlock {
 public:
  virtual bool present() const = 0;
  [[nodiscard]] virtual AmdR600UvdStatus fetch(driver::IFirmwareSource& source) = 0;
  virtual bool fetched() const = 0;
  virtual void clear() = 0;
  virtual uint64_t buffer_bytes() const = 0;
  virtual uint64_t buffer_alignment() const = 0;
  [[nodiscard]] virtual AmdR600UvdStatus set_memory(driver::IRegisterSpace& buffer, uint64_t buffer_mc, ArrayView<uint32_t> ring,
                                                    uint64_t ring_gpu) = 0;
  [[nodiscard]] virtual AmdR600UvdStatus load() = 0;
  [[nodiscard]] virtual AmdR600UvdStatus start(IAmdR600UvdClocks& clocks) = 0;
  [[nodiscard]] virtual AmdR600UvdStatus ib_test(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                 IAmdR600UvdClocks& clocks) = 0;
  // Section 17 (a client closed): a destroy message for `handle` from the kernel's message page. The caller holds the decode clocks.
  [[nodiscard]] virtual AmdR600UvdStatus destroy_session(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                         uint32_t handle) = 0;
  virtual void stop() = 0;
  virtual bool started() const = 0;
  // The MC address of the VCPU buffer (its 256 MiB segment is the firmware segment of the stream checks); 0 before set_memory().
  virtual uint64_t buffer_mc() const = 0;
  virtual amd_radeon::AmdRadeonRing& ring() = 0;
  virtual amd_radeon::AmdRadeonFenceRing& fences() = 0;
  virtual amd_radeon::IAmdRadeonCpPackets* packets() = 0;

 protected:
  IAmdR600UvdBlock() = default;
  ~IAmdR600UvdBlock() = default;
};

class AmdR600Mmio;
// An AmdR600UvdEngine over `mmio` (AmdR600Uvd.cpp), for code that cannot include AmdR600Uvd.hpp. Null when the allocation failed.
[[nodiscard]] UniquePointer<IAmdR600UvdBlock> make_uvd_engine(AmdR600Mmio& mmio, allocators::IAllocator& allocator);
// The chip's UPLL (AmdR600UvdClocks of AmdR600Clocks.hpp) over the BIOS SPLL reference (10 kHz units), for the same reason. Null when
// the allocation failed.
[[nodiscard]] UniquePointer<IAmdR600UvdClocks> make_uvd_clocks(AmdR600Mmio& mmio, allocators::IAllocator& allocator, uint32_t spll_reference);

}  // namespace hardware::amd_r600
