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

// The UVD bring-up of an R600/R700 (docs/Hardware/AMD/R600R700.md 13.1, 7.2 steps 8, 12 and 13, 8.1, the UVD rows of 16): the firmware
// file of the chip, the VCPU buffer in VRAM (firmware at offset 0, heap, stack and sessions; the fence word at the firmware size rounded
// up to 8 bytes, the kernel's messages in its last page), the three VCPU cache windows, the start sequence with the UVD clocks, the UVD
// ring with its test and its initial packets, the chip fixes, the IB test with the kernel's create and destroy messages, and the stop.
//
// Reused from RadeonKmsCore (amd_radeon, RadeonKmsCore.md 13.1, not copied): the generation and chip ids, the buffer size and the cache
// window values (uvd_firmware_buffer_bytes, uvd_cache_windows, uvd_chip_id), the start, stop and init-packet sequences, the chip fixes
// (AmdRadeonUvd::start/stop/emit_init/apply_chip_fixes), the ring pointers, fence/IB/semaphore packets and the ring test register
// (AmdRadeonUvdRingHardware, AmdRadeonUvdPackets, AmdRadeonUvdScratch), and the message IB (AmdRadeonUvd::write_message_ib).
// What this file adds is what AmdRadeonUvd expects from a byte view of the buffer and this unit reaches through the BAR 0 window
// instead (an IRegisterSpace: the firmware copy, the fence slot and the message page; status file, integration request), and the order
// of 7.2.
//
// The RV730 copies of the tiling configuration (13.1 last line, 16) are written with the engine defaults (AmdR600Engine, 7.6).
//
// Threads: fetch/set_memory/load/start/stop are bring-up calls of one thread (the sequence driver). Once started, the ring and its
// fences are used through the scheduler from any thread; ib_test() may run in parallel with other submissions.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r600 {

class AmdR600UvdEngine final : public IAmdR600UvdBlock {
 public:
  AmdR600UvdEngine(AmdR600Mmio& mmio, allocators::IAllocator& allocator);
  AmdR600UvdEngine(const AmdR600UvdEngine&) = delete;
  AmdR600UvdEngine& operator=(const AmdR600UvdEngine&) = delete;

  // Whether the chip has UVD (AmdR600Chip::uvd()).
  bool present() const override { return version_ != amd_radeon::UvdVersion::None; }
  amd_radeon::UvdVersion version() const { return version_; }

  // 7.1 / 8.1: reads the chip's UVD file. Absent, NoFirmware or BadFirmware leave nothing behind.
  [[nodiscard]] AmdR600UvdStatus fetch(driver::IFirmwareSource& source) override;
  bool fetched() const override { return engine_.has_value(); }
  // Drops the firmware and the memory (after stop()).
  void clear() override;

  // 13.1: the bytes of the VCPU buffer (align_4KiB(firmware + 8) + stack + heap + 10 sessions), and an alignment that keeps it inside
  // one 256 MiB segment (the power of two at or above the size). 0 before fetch().
  uint64_t buffer_bytes() const override;
  uint64_t buffer_alignment() const override;

  // The memory: `buffer` is the CPU's window onto the VCPU buffer in VRAM (its offset 0 is MC address `buffer_mc`, at least
  // buffer_bytes() long); `ring` is the CPU view of the ring (kUvdRingBytes) at GPU address `ring_gpu`. Both must outlive the started
  // engine.
  [[nodiscard]] AmdR600UvdStatus set_memory(driver::IRegisterSpace& buffer, uint64_t buffer_mc, ArrayView<uint32_t> ring, uint64_t ring_gpu) override;

  // 7.2 step 8, 13.1 "Resume": the firmware copied to offset 0 of the buffer and the rest cleared (fence word included), then the
  // cache windows, UVD_LMI_ADDR_EXT, UVD_LMI_EXT40_ADDR, and UVD_FW_START (1.0) or UVD_VCPU_CHIP_ID (2.2).
  [[nodiscard]] AmdR600UvdStatus load() override;
  // 7.2 step 12, 13.1 "Start": clocks 10000/10000 (53300/40000 on RV740), the start sequence, the ring, the ring test, the initial
  // packets, clocks off (VCLK = DCLK = 0), the chip fixes. On failure the block is stopped and the clocks are off.
  [[nodiscard]] AmdR600UvdStatus start(IAmdR600UvdClocks& clocks) override;
  // 7.2 step 13: clocks at the decode defaults, the create and the destroy message of handle 1, clocks off. The ring must be attached
  // to `scheduler` (RingIndex::Uvd) and the router must reach packets().
  [[nodiscard]] AmdR600UvdStatus ib_test(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                         IAmdR600UvdClocks& clocks) override;
  // 13.1 "Stop" (also the suspend step of 7.2); every pending UVD fence completes as failed. Safe without start().
  // A destroy message of `handle` (a stream a client left open), through the kernel's message page. NotStarted before start(),
  // IbTestFailed when the message did not complete.
  [[nodiscard]] AmdR600UvdStatus destroy_session(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                 uint32_t handle) override;
  void stop() override;
  bool started() const override { return started_; }

  // For the scheduler: valid from fetch() on.
  amd_radeon::AmdRadeonRing& ring() override { return ring_; }
  amd_radeon::AmdRadeonFenceRing& fences() override { return fences_; }
  amd_radeon::IAmdRadeonCpPackets* packets() override { return packets_.has_value() ? &packets_.value() : nullptr; }

  uint64_t buffer_mc() const override { return buffer_mc_; }
  // The fence word (RadeonKmsCore 10.3: at the firmware size rounded up to 8 bytes) and the message page (the last 4 KiB).
  uint64_t fence_offset() const { return (image_.size() + 7) & ~uint64_t{7}; }
  uint64_t message_offset() const { return buffer_bytes() - amd_radeon::uvd::kGpuPage; }

 private:
  class FenceSource final : public amd_radeon::AmdRadeonFenceRing::ISource {
   public:
    explicit FenceSource(AmdR600UvdEngine& uvd) : uvd_(uvd) {}
    uint32_t read_fence_slot() override;
    bool locked_up() override;

   private:
    AmdR600UvdEngine& uvd_;
  };

  [[nodiscard]] bool write_message(uint32_t type, uint32_t handle);
  [[nodiscard]] AmdR600UvdStatus send_message(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool, uint32_t type,
                                              uint32_t handle);

  AmdR600Mmio& mmio_;
  amd_radeon::UvdVersion version_;
  ByteBuffer image_;
  amd_radeon::UvdFirmware firmware_;
  Optional<amd_radeon::AmdRadeonUvd> engine_;
  Optional<amd_radeon::AmdRadeonUvdPackets> packets_;
  amd_radeon::AmdRadeonUvdRingHardware ring_hardware_;
  amd_radeon::AmdRadeonRing ring_;
  FenceSource fence_source_;
  amd_radeon::AmdRadeonFenceRing fences_;
  driver::IRegisterSpace* buffer_ = nullptr;
  uint64_t buffer_mc_ = 0;
  ArrayView<uint32_t> ring_words_;
  uint64_t ring_gpu_ = 0;
  kernel::Mutex message_lock_;   // ib_test(): the message page and the clocks belong to one test until its last IB completed
  bool started_ = false;
};

}  // namespace hardware::amd_r600
