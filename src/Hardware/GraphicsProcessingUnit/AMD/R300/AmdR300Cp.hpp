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

// The command processor of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 7.6, 8, 10 and the R420 entry of 16): packet
// encoders, the microcode load, ring set-up and stop, the ring-start state, ring and indirect-buffer tests, indirect buffers, fences,
// the BITBLT_MULTI page copy and the RS690/RS740 CP DMA copy, and the R420 resynchronisation.
//
// The ring arithmetic (allocation, padding, commit, lock-up test) is RadeonKmsCore's AmdRadeonRing; this class is its hardware half
// (read and write pointer) and the source of the fence ring (the fence scratch register's write-back copy).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

// 10.1.
namespace packet {
inline constexpr uint32_t kType2 = 0x80000000u;
inline constexpr uint32_t kOneRegWr = 1u << 15;
// Type 0: `count` data words (1 to 16384) to consecutive registers from `reg` (a byte offset below 0x8000).
constexpr uint32_t type0(uint32_t reg, uint32_t count) { return ((count - 1) & 0x3FFFu) << 16 | ((reg >> 2) & 0x1FFFu); }
constexpr uint32_t type0_one_reg(uint32_t reg, uint32_t count) { return type0(reg, count) | kOneRegWr; }
// Type 3: opcode with `count` parameter words.
constexpr uint32_t type3(uint32_t opcode, uint32_t count) { return 3u << 30 | ((count - 1) & 0x3FFFu) << 16 | (opcode & 0xFFu) << 8; }
inline constexpr uint32_t kNop = 0x10, kDrawVbuf = 0x28, kDrawImmd = 0x29, kDrawIndx = 0x2A, kLoadVbpntr = 0x2F, kClearZmask = 0x32;
inline constexpr uint32_t kIndxBuffer = 0x33, kDrawVbuf2 = 0x34, kDrawImmd2 = 0x35, kDrawIndx2 = 0x36, kClearHiz = 0x37;
inline constexpr uint32_t kClearCmask = 0x38, kDraw128 = 0x39, kBitbltMulti = 0x9B;
// Header decode.
constexpr uint32_t type_of(uint32_t header) { return header >> 30; }
constexpr uint32_t count_of(uint32_t header) { return ((header >> 16) & 0x3FFFu) + 1; }
constexpr uint32_t reg_of(uint32_t header) { return (header & 0x1FFFu) << 2; }
constexpr uint32_t opcode_of(uint32_t header) { return (header >> 8) & 0xFFu; }
}  // namespace packet

namespace cp_reg {
inline constexpr uint32_t kGenIntStatus = 0x0044, kSwIntFire = 1u << 26;
inline constexpr uint32_t kHostPathCntl = 0x0130, kHdpReadBufferInvalidate = 1u << 27;
inline constexpr uint32_t kCpRbBase = 0x0700, kCpRbCntl = 0x0704, kCpRbRptrAddr = 0x070C, kCpRbRptr = 0x0710, kCpRbWptr = 0x0714;
inline constexpr uint32_t kCpRbWptrDelay = 0x0718, kCpRbRptrWr = 0x071C;
inline constexpr uint32_t kCpDmaSrc = 0x0720;   // 0x0720 / 0x0724 / 0x0728: unnamed in every source (open gap)
inline constexpr uint32_t kCpIbBase = 0x0738, kCpCsqCntl = 0x0740, kCpCsqMode = 0x0744;
inline constexpr uint32_t kScratchUmsk = 0x0770, kScratchAddr = 0x0774, kCpResyncAddr = 0x0778;
inline constexpr uint32_t kCpMeRamAddr = 0x07D4, kCpMeRamDatah = 0x07DC, kCpMeRamDatal = 0x07E0;
inline constexpr uint32_t kScratchReg0 = 0x15E0;
inline constexpr uint32_t kDstPipeConfig = 0x170C, kDstcacheCtlstat = 0x1714, kWaitUntil = 0x1720, kIsyncCntl = 0x1724;
inline constexpr uint32_t kVapIndexOffset = 0x208C, kR500Unnamed20C8 = 0x20C8;
inline constexpr uint32_t kGbEnable = 0x4008, kGbMspos0 = 0x4010, kGbMspos1 = 0x4014, kGbTileConfig = 0x4018, kGbSelect = 0x401C;
inline constexpr uint32_t kGbAaConfig = 0x4020, kGaEnhance = 0x4274, kGaPolyMode = 0x4288, kGaRoundMode = 0x428C, kSuRegDest = 0x42C8;
inline constexpr uint32_t kScScissorsTl = 0x43E0, kScScissorsBr = 0x43E4, kRb3dDstcacheCtlstat = 0x4E4C, kZbZcacheCtlstat = 0x4F18;
// RB_CNTL fields.
inline constexpr uint32_t kRbBlockSize = 9u << 8, kRbMaxFetch = 1u << 18, kRbBufSwap32 = 2u << 16, kRbNoUpdate = 1u << 27;
inline constexpr uint32_t kRbRptrWrEna = 1u << 31;
// WAIT_UNTIL bits.
inline constexpr uint32_t kWaitGuiDmaIdle = 1u << 9, kWait2dIdleClean = 1u << 16, kWait3dIdleClean = 1u << 17;
inline constexpr uint32_t kWaitHostIdleClean = 1u << 18;
}  // namespace cp_reg

enum class CpStatus : uint8_t { Ok, BadMicrocode, BadRing, RingFull, Timeout, NotRunning };

class AmdR300Cp final : public amd_radeon::IAmdRadeonRingHardware {
 public:
  explicit AmdR300Cp(AmdR300Access& access) : access_(access), ring_(*this) {}
  AmdR300Cp(const AmdR300Cp&) = delete;
  AmdR300Cp& operator=(const AmdR300Cp&) = delete;

  // 8: a flat array of big-endian 32-bit words, a non-zero multiple of 8 bytes, loaded pair by pair (high word first). The CP must be
  // stopped. A GUI-idle wait that expires is reported through `gui_idle_timeout` and is not fatal.
  [[nodiscard]] CpStatus load_microcode(ConstByteView image, bool* gui_idle_timeout = nullptr);

  // 10.2 steps 2-10. `ring` is the CPU view of the ring (a power of two of at least 16 dwords and at most 2^23 dwords) at GPU address
  // `ring_gpu`; `writeback` the CPU view of the 4096-byte write-back page at `writeback_gpu`, or empty to run without write-back.
  [[nodiscard]] CpStatus start(ArrayView<uint32_t> ring, uint64_t ring_gpu, ByteView writeback, uint64_t writeback_gpu);
  // 10.2 stop. Wait::Timeout if a wait expired (the registers are written anyway).
  [[nodiscard]] Wait stop();
  bool running() const { return running_; }
  uint32_t rb_cntl() const { return rb_cntl_; }
  static uint32_t ring_bufsz(uint32_t ring_bytes);   // ceil(log2(bytes / 8))

  amd_radeon::AmdRadeonRing& ring() { return ring_; }

  // 7.6: the ring-start state for `pipes` pixel pipes and the GB_TILE_CONFIG value of 7.5.
  [[nodiscard]] CpStatus emit_ring_start(uint32_t pipes, uint32_t tile_config);
  // 10.4 ring test on scratch register `scratch_reg`.
  [[nodiscard]] CpStatus ring_test(uint32_t scratch_reg);
  // 10.5: runs `dwords` at `gpu`. `position_scratch` (0: none) gets the ring position after the packet, for hang attribution.
  [[nodiscard]] CpStatus emit_indirect_buffer(uint64_t gpu, uint32_t dwords, uint32_t position_scratch = 0);
  // 10.4 IB test: fills `ib` (8 dwords at `ib_gpu`) and runs it.
  [[nodiscard]] CpStatus ib_test(uint32_t scratch_reg, ArrayView<uint32_t> ib, uint64_t ib_gpu);
  // 10.6: a fence with `seq` in `fence_scratch`; `host_path_cntl` is the HOST_PATH_CNTL value saved at start-up (7.2 step 9).
  [[nodiscard]] CpStatus emit_fence(uint32_t fence_scratch, uint32_t seq, uint32_t host_path_cntl);
  // The fence scratch register's write-back copy (or the register itself without write-back).
  uint32_t read_scratch(uint32_t scratch_reg);
  // 10.7: copies `pages` 4 KiB pages; the chunks of at most 8191 pages go from the end of the range to its start. Then the cache flush
  // and wait; the caller emits the fence. Addresses must be 4 KiB aligned and below 4 GiB.
  [[nodiscard]] CpStatus emit_page_copy(uint64_t src_gpu, uint64_t dst_gpu, uint64_t pages);
  // 10.8 (RS690/RS740): copies `bytes`; the caller emits the fence.
  [[nodiscard]] CpStatus emit_dma_copy(uint64_t src_gpu, uint64_t dst_gpu, uint64_t bytes);
  // 16, R420 group: right after CP init; and the DC_FINISH before suspend or shutdown.
  [[nodiscard]] CpStatus emit_resync(uint32_t scratch_reg);
  [[nodiscard]] CpStatus emit_dc_finish();

  // amd_radeon::IAmdRadeonRingHardware.
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;

 private:
  [[nodiscard]] CpStatus reserve(uint32_t words);
  void reg(uint32_t offset, uint32_t value) {
    ring_.write(packet::type0(offset, 1));
    ring_.write(value);
  }

  AmdR300Access& access_;
  amd_radeon::AmdRadeonRing ring_;
  ByteView writeback_;
  uint32_t rb_cntl_ = 0;
  bool running_ = false;
};

// The fence slot of a ring for RadeonKmsCore's AmdRadeonFenceRing: the scratch register's value, and the lock-up test of 6.5 (GUI
// active and the read pointer not moving for `timeout_us` with fences outstanding).
class AmdR300FenceSource final : public amd_radeon::AmdRadeonFenceRing::ISource {
 public:
  AmdR300FenceSource(AmdR300Cp& cp, AmdR300Access& access, uint32_t scratch_reg, uint64_t timeout_us = 10'000'000)
      : cp_(cp), access_(access), scratch_(scratch_reg), timeout_us_(timeout_us) {}
  void set_outstanding(bool outstanding) { outstanding_ = outstanding; }
  uint32_t read_fence_slot() override { return cp_.read_scratch(scratch_); }
  bool locked_up() override;

 private:
  AmdR300Cp& cp_;
  AmdR300Access& access_;
  uint32_t scratch_;
  uint64_t timeout_us_;
  bool outstanding_ = true;
};

}  // namespace hardware::amd_r300
