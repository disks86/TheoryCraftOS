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
// The UVD and VCE engines of Southern and Sea Islands (docs/Hardware/AMD/SouthernSeaIslands.md 13.1 and 14.2, the sequences of
// docs/Hardware/AMD/VideoCodecs.md 7.1 to 7.5, 9.1, 10 and 18): UVD 3.1 (GFX6) and 4.2 (GFX7), VCE 1.0 (Tahiti, Pitcairn, Cape Verde) and
// 2.0 (GFX7). The register sequences are the AmdVideo library's (AmdVideoUvd, AmdVideoVce); this file supplies what the family unit owns:
//   - the platform hooks (the UVD context space, SRBM_SOFT_RESET.SOFT_RESET_UVD, CURRENT_PG_STATUS.UVD_PG_STATUS, SRBM_STATUS2.VCE_BUSY);
//   - the memory: one system-memory block per engine (VCPU buffer, rings, fence slots, the test IBs and messages) entered into the GART,
//     which is the only way these engines reach system memory once the AGP aperture is closed (7.4 step 9). Each block is aligned to a
//     power of two not smaller than itself, so it never crosses a 256 MiB segment (UVD 3.1/4.2, 9.1); VCE 1.0's block is 32 KiB aligned
//     and below 4 GiB. An IB, message or feedback buffer above 4 GiB cannot be reached (UVD_RBC_IB_BASE is 32 bits, VCE before 4.0 takes 32-bit
//     offsets): such a placement fails the engine with AddressRange instead of submitting;
//   - the boot clocks (I2a: UVD 3.1 53300/40000, 4.2 10000/10000; VCE 53300/40000, VideoCodecs.Legacy.md 1.10), the UVD 4.2 ungating, the
//     start, the ring tests and the IB tests of 18 (create and destroy session messages with a fence each), the GFX7 VCE clock gating
//     after the start (15.1, J4), and the stop in the reverse order;
//   - the interrupt half of 14.2 (sources 124 and 167, counted per ring).
// A failing engine is left stopped and its memory given back; it does not fail the device (the engine reports why). The fences are read
// from memory while the waits poll, so a test passes only when the engine wrote the fence; the interrupt counters say whether its trap
// came (VCE 1.0 has no trap interrupt on GFX6: source 167 is GFX7 only).
// Threads: start(), stop() run in the device's thread; video_interrupt() in the interrupt work (atomics only).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVce.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_si {

// Registers of the platform hooks (SouthernSeaIslands.md 5.1 / VideoCodecs.Sequences.md; the bit positions of VCE_BUSY and UVD_PG_STATUS
// and the CURRENT_PG_STATUS address are not in the documents: status file, open gaps).
inline constexpr uint32_t kVideoSrbmSoftReset = 0xE60;
inline constexpr uint32_t kSoftResetUvd = 1u << 18;
inline constexpr uint32_t kVideoSrbmStatus2Gfx6 = 0xEC4, kVideoSrbmStatus2Gfx7 = 0xE4C;
inline constexpr uint32_t kSrbmStatus2VceBusy = 1u << 7;
inline constexpr uint32_t kCurrentPgStatus = 0xC020029C, kCurrentPgStatusApu = 0xD020029C;
inline constexpr uint32_t kCurrentPgStatusUvd = 1u << 2;

// The VideoCodecs catalog's name of a chip.
amd_video::Chip video_chip(Chip chip);
amd_video::UvdModel si_uvd_model(const ChipInfo& info);
amd_video::VceModel si_vce_model(const ChipInfo& info);

// amd_video::AmdVideoPlatform over the register access.
class AmdSiVideoPlatform final : public amd_video::AmdVideoPlatform {
 public:
  AmdSiVideoPlatform(AmdSiRegisterAccess& access, const ChipInfo& info) : access_(access), info_(info) {}
  uint32_t uvd_context_read(uint32_t index) override;
  void uvd_context_write(uint32_t index, uint32_t value) override;
  void uvd_block_reset(bool assert) override;
  // GFX7 only (UVD 4.2 power gating); GFX6 has no UVD power gating and answers false.
  bool uvd_power_gated() override;
  bool vce_busy() override;
  // VCE 3 pipes only; VCE 1.0 / 2.0 have one pipe and never select one: false, nothing locked.
  [[nodiscard]] bool select_vce_pipe(uint32_t pipe) override;
  void restore_vce_pipe() override {}

 private:
  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
};

enum class VideoStatus : uint8_t {
  Off,             // not started, or stopped
  Running,         // started; the ring and IB tests passed
  NoEngine,        // the chip has none (Hainan: no UVD; Oland, Hainan: no VCE)
  NoFirmware,      // the file is not there (an ordinary machine without it); nothing touched
  BadFirmware,     // the file is there but unusable (`firmware` says why)
  NoMemory,        // the block could not be allocated or entered into the GART
  AddressRange,    // the GART address is one the engine cannot reach (above 4 GiB for an IB, or across a segment)
  ClockFailed,     // the boot clocks could not be set (`clocks`)
  EngineFailed,    // the library's start sequence failed (`engine`)
  RingTestFailed,  // a ring test did not complete (`failed_ring`)
  IbTestFailed,    // an IB's fence did not come (`failed_ring`)
};
const char* video_status_name(VideoStatus status);

struct VideoEngineReport {
  VideoStatus status = VideoStatus::Off;
  amd_video::EngineStatus engine = amd_video::EngineStatus::Ok;
  amd_video::FirmwareError firmware = amd_video::FirmwareError::None;
  VideoClockStatus clocks = VideoClockStatus::Done;
  uint32_t firmware_version = 0;      // the header's ucode_version
  uint64_t block_gpu = 0;             // GART address of the engine's block (the VCPU buffer starts it)
  uint64_t block_bytes = 0;
  uint32_t failed_ring = 0;
  uint32_t ring_test_value = 0;       // UVD: UVD_CONTEXT_ID after the ring test; VCE: the read pointer that moved
  uint32_t fences = 0;                // fences seen in memory by the IB tests
};

struct VideoSetup {
  AmdSiRegisterAccess* access = nullptr;
  const ChipInfo* info = nullptr;
  Chip chip = Chip::Count;
  allocators::IAllocator* allocator = nullptr;
  AmdSiGart* gart = nullptr;
  driver::IFirmwareSource* firmware = nullptr;   // null: NoFirmware
  IAmdSiVideoClockControl* clocks = nullptr;     // required
  AmdSiGating* gating = nullptr;                 // GFX7 VCE clock gating (may be null: nothing gated)
  AmdSiEngines* engines = nullptr;               // processes the IH while a wait polls (may be null)
  uint32_t gb_addr_config = 0;                   // GB_ADDR_CONFIG (7.6), copied to the UDEC registers
};

class AmdSiVideo final : public IAmdSiVideoInterrupts {
 public:
  static constexpr uint32_t kRingBytes = 4096;
  static constexpr uint32_t kTestHandle = 1;
  static constexpr uint64_t kFenceTimeoutUs = 1'000'000;   // the IB tests' fence wait (18)
  static constexpr uint32_t kRingTestPolls = 10'000, kRingTestPollUs = 10;   // 100 ms
  static constexpr uint64_t kFencePollUs = 100;
  // Offsets in the page after the rings.
  static constexpr uint32_t kFenceOffset = 0, kFeedbackOffset = 256, kUvdIbOffset = 512, kUvdMessageOffset = 1024;

  explicit AmdSiVideo(const VideoSetup& setup);
  ~AmdSiVideo();
  AmdSiVideo(const AmdSiVideo&) = delete;
  AmdSiVideo& operator=(const AmdSiVideo&) = delete;

  // Brings up UVD, then VCE; each one on its own (a failure of one leaves the other alone). Returns true when every engine the chip has runs.
  bool start();
  // VCE then UVD: ungated, stopped, the memory unmapped and given back. Safe when nothing runs.
  void stop();

  const VideoEngineReport& uvd() const { return uvd_report_; }
  const VideoEngineReport& vce() const { return vce_report_; }
  bool uvd_running() const { return uvd_report_.status == VideoStatus::Running; }
  bool vce_running() const { return vce_report_.status == VideoStatus::Running; }
  bool vce_retained() const { return vce_retained_; }
  amd_video::UvdModel uvd_model() const { return uvd_model_; }
  amd_video::VceModel vce_model() const { return vce_model_; }

  // IAmdSiVideoInterrupts (14.2): source 124, and 167 with the ring in the source data.
  void video_interrupt(IhSource source, uint32_t source_data) override;
  uint64_t uvd_interrupts() const { return __atomic_load_n(&uvd_traps_, __ATOMIC_ACQUIRE); }
  uint64_t vce_interrupts(uint32_t ring) const { return ring < 2 ? __atomic_load_n(&vce_traps_[ring], __ATOMIC_ACQUIRE) : 0; }
  uint64_t stray_interrupts() const { return __atomic_load_n(&stray_, __ATOMIC_ACQUIRE); }

 private:
  struct Block {
    driver::DmaBuffer memory;
    uint64_t gpu = 0;
    bool mapped = false;
  };
  struct Ring {
    uint32_t offset = 0;       // in the block
    uint32_t wptr = 0;         // dwords
  };

  VideoStatus start_uvd();
  VideoStatus start_vce();
  void stop_uvd();
  void stop_vce();
  [[nodiscard]] bool load(bool uvd, ByteBuffer& file, amd_video::FirmwareHeader* header, VideoEngineReport& report);
  [[nodiscard]] VideoStatus allocate(Block& block, uint64_t bytes, uint64_t alignment);
  void release(Block& block);
  // Writes `words` at the ring's write pointer (wrapping) once the engine's read pointer leaves room, then the write pointer register.
  [[nodiscard]] bool submit(Block& block, Ring& ring, uint32_t wptr_register, uint32_t rptr_register, ArrayView<const uint32_t> words);
  [[nodiscard]] bool wait_memory(Block& block, uint32_t offset, uint32_t wanted);
  void pump();
  VideoStatus uvd_tests();
  VideoStatus vce_tests();

  AmdSiRegisterAccess& access_;
  Chip chip_;
  allocators::IAllocator& allocator_;
  AmdSiGart& gart_;
  driver::IFirmwareSource* firmware_;
  IAmdSiVideoClockControl& clocks_;
  AmdSiGating* gating_;
  AmdSiEngines* engines_;
  uint32_t gb_addr_config_;

  AmdSiRegisterWindow window_;
  amd_video::AmdVideoRegisters regs_;
  AmdSiVideoPlatform platform_;
  amd_video::AmdVideoUvd uvd_engine_;
  amd_video::AmdVideoVce vce_engine_;
  amd_video::UvdModel uvd_model_;
  amd_video::VceModel vce_model_;
  amd_video::DecodeRingRegs decode_regs_;

  Block uvd_block_, vce_block_;
  Ring uvd_ring_, vce_rings_[2];
  amd_video::AmdVideoUvdConfig uvd_config_;
  amd_video::AmdVideoVceConfig vce_config_;
  uint32_t uvd_page_ = 0, vce_page_ = 0, vce_ib_ = 0;   // offsets in the blocks
  uint32_t sequence_ = 0;
  bool create_preencode_ = false;
  bool vce_retained_ = false;   // a stop found VCE busy: its block stays mapped
  VideoEngineReport uvd_report_, vce_report_;

  uint64_t uvd_traps_ = 0, vce_traps_[2] = {}, stray_ = 0;
};

}  // namespace hardware::amd_si
