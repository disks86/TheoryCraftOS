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

// The video engines of a Navi 1x: VCN 2.0 and JPEG 2.0 (docs/Hardware/AMD/Navi1x.md section 13; VideoCodecs.md 4.2, 4.3, 7.1, 7.6, 7.7,
// 7.9, 9.2, 15.4 and 18.6), brought up with the VideoCodecs unit's sequences over this GPU's registers, memory, doorbells and SMU:
//
//   1. the SMU powers VCN up (PowerUpVcn, argument 1, when the VCN_PG feature is enabled; 15.6);
//   2. NBIO is told the VCN doorbell range: BIF_MMSCH0_DOORBELL_RANGE OFFSET = 0x310 (D, the 64-bit slot 0x188 x 2), SIZE = 8;
//   3. the VCPU buffer (9.2: stack, context and fw_shared; the firmware itself is the PSP's, at the address the PSP answered for the VCN
//      image) in GTT, fw_shared filled as before the first boot (VCN 2.x: MULTI_QUEUE);
//   4. the decode ring and both encode rings (512 dwords each, 7.1 step 3) in GTT;
//   5. the start: with dynamic power gating (VCN_DPG, the discrete chips) the DPG start of 7.7 through the LMA window, otherwise the
//      start of 7.6; the clock-gating mode follows VCN_MGCG;
//   6. JPEG: PowerUpJpeg (JPEG_PG enabled), its ring in GTT, the start of 7.9 (the UVDJ tile under JPEG_PG, clock gating per JPEG_MGCG);
//   7. the ring tests of 18.6 (decode: UVD_SCRATCH9 seeded and written by PACKET0; each encode ring: END and the read pointer moves, in DPG
//      under a DPG pause; JPEG: UVD_JPEG_PITCH written by PACKETJ through doorbell D + 1).
//   A failure undoes what was done (engines stopped, blocks powered down through the SMU, the doorbell range closed, buffers released).
//
// The rings are written here only for the ring tests. Job submission (the amd_video::AmdVideoRing objects and the upper interface
// AmdVideoCodecDevice) waits for integration request R9: AmdVideoRing places its ring and fence slot in memory it allocates itself and
// gives the engine their bus addresses, which a Navi 1x engine cannot reach (its MC space has no AGP window by default, AmdgpuCore 9.2,
// and the GART sits below VRAM).
//
// Interrupts (13, VideoCodecs 4.3): client VCN (0x10); 124 decode, 119 + i encode ring i, 153 JPEG. route() names the ring of an entry.
// Doorbells (4.2): decode D, encode i D + 2 + i (SR-IOV D + 1 + i), JPEG D + 1.
//
// A virtual function starts VCN through the MMSCH (7.10); that path is not built here (start() refuses a VF: kVirtualFunction).
//
// Thread safety: start() and stop() run in the device's bring-up and stop under its life-cycle lock. route() is a pure function.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

inline constexpr amd_video::IpVersion kVcnVersion{2, 0, 0};       // VCN 2.0.0 and 2.0.2 run the same sequences (13)
inline constexpr uint32_t kVcnDoorbell = doorbell::kVcnFirst * 2;  // D = 0x310 (32-bit doorbell units)
inline constexpr uint32_t kVcnDoorbellRangeSize = 8;              // eight 32-bit doorbells (13)
inline constexpr uint32_t kVideoRingBytes = 2048;                 // 512 dwords per ring (VideoCodecs 7.1 step 3)
inline constexpr uint32_t kVcnSegments = 2;                       // the VCN 2.0 registers use segments 0 and 1 (5.1)

// The rings of 13 and their 32-bit doorbell indices (4.2). Empty for a ring the configuration does not have.
enum class VideoRing : uint8_t { kDecode, kEncode0, kEncode1, kJpeg };
[[nodiscard]] Optional<uint32_t> video_doorbell(VideoRing ring, bool virtual_function);
// BIF_MMSCH0_DOORBELL_RANGE: OFFSET = D and SIZE = 8 when `enable`, SIZE = 0 otherwise (13).
uint32_t vcn_doorbell_range_value(bool enable);

// 13 / VideoCodecs 4.3: the ring an IH entry of client VCN names, or empty (another client, an unknown source).
[[nodiscard]] Optional<VideoRing> route_video_interrupt(const amd_core::IvEntry& iv);

enum class VideoStep : uint8_t {
  kNone,
  kAbsent,            // no VCN in the layout, or the chip's flags give no VCN (Cyan Skillfish: the reference does not enable it)
  kVirtualFunction,   // a VF starts VCN through the MMSCH (7.10), not built here
  kNoFirmware,        // the PSP did not load the VCN image (no address for window 0)
  kPower,             // the SMU refused PowerUpVcn or PowerUpJpeg (report.smu)
  kOutOfMemory,
  kConfig,            // amd_video refused the configuration (report.engine)
  kVcnStart,          // report.engine
  kJpegStart,         // report.engine
  kDecodeRingTest,
  kEncodeRingTest,    // report.ring names the ring
  kJpegRingTest,
  kNotReady,          // started twice
};
const char* video_step_name(VideoStep step);

struct VideoReport {
  VideoStep step = VideoStep::kNone;
  amd_video::EngineStatus engine = amd_video::EngineStatus::Ok;
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
  VideoRing ring = VideoRing::kDecode;
  bool dpg = false;
};

struct VideoInputs {
  const ChipInfo* chip = nullptr;
  bool vcn_present = false;            // the layout lists VCN
  uint32_t vcn_bases[kVcnSegments] = {};
  uint32_t gb_addr_config = 0;         // GB_ADDR_CONFIG (7.5)
  bool virtual_function = false;
  uint64_t psp_vcn_address = 0;        // where the PSP placed the VCN image (amd_fw PspLoadResult::tmr_address); 0: not loaded
  uint32_t vcn_ucode_bytes = 0;        // the image's ucode size (the firmware part is the PSP's: only checked for a layout)
};

class AmdNavi1xVideo {
 public:
  // `registers`: the register BAR (VCN at base[segment] + dword, NBIO); `doorbells`: the doorbell BAR from 32-bit index 0.
  AmdNavi1xVideo(driver::IRegisterSpace& registers, driver::IRegisterSpace& doorbells, driver::ITimeSource& time, IAmdNavi1xGpuMemory& memory,
                 IAmdNavi1xVideoPower& power);
  ~AmdNavi1xVideo() { stop(); }
  AmdNavi1xVideo(const AmdNavi1xVideo&) = delete;
  AmdNavi1xVideo& operator=(const AmdNavi1xVideo&) = delete;

  [[nodiscard]] VideoStep start(const VideoInputs& inputs, VideoReport* report = nullptr);
  // JPEG stopped and powered down, VCN stopped (15.4; DPG: the DPG stop) and powered down, the doorbell range closed, buffers released.
  // Safe when not started.
  void stop();

  bool vcn_running() const { return vcn_running_; }
  bool jpeg_running() const { return jpeg_running_; }
  bool dpg() const { return dpg_; }
  const amd_video::AmdVideoVcnConfig& vcn_config() const { return config_; }

 private:
  [[nodiscard]] VideoStep fail(VideoStep step, VideoReport& report);
  [[nodiscard]] bool allocate(uint64_t bytes, amd_fw::GpuBuffer* out);
  void release(amd_fw::GpuBuffer& buffer);
  [[nodiscard]] VideoStep start_vcn(const VideoInputs& inputs, VideoReport& report);
  [[nodiscard]] VideoStep start_jpeg(const VideoInputs& inputs, VideoReport& report);
  [[nodiscard]] bool decode_ring_test();
  [[nodiscard]] bool encode_ring_test(uint32_t ring);
  [[nodiscard]] bool jpeg_ring_test();
  void write_ring(amd_fw::GpuBuffer& ring, uint32_t* wptr, ArrayView<const uint32_t> words);
  void doorbell_range(bool enable);
  void stop_jpeg();
  void stop_vcn();

  driver::IRegisterSpace& registers_;
  driver::IRegisterSpace& doorbells_;
  driver::ITimeSource& time_;
  IAmdNavi1xGpuMemory& memory_;
  IAmdNavi1xVideoPower& power_;
  uint32_t bases_[kVcnSegments] = {};
  amd_video::AmdVideoRegisters regs_;
  amd_video::AmdVideoVcn vcn_;
  amd_video::AmdVideoJpeg jpeg_;
  amd_video::FwShared shared_;
  amd_video::AmdVideoVcnConfig config_;
  amd_video::AmdVideoJpegConfig jpeg_config_;
  amd_fw::GpuBuffer vcpu_, decode_ring_, encode_ring_[2], jpeg_ring_;
  uint32_t decode_wptr_ = 0, encode_wptr_[2] = {}, jpeg_wptr_ = 0;
  bool dpg_ = false;
  bool vcn_powered_ = false, jpeg_powered_ = false, range_open_ = false;
  bool vcn_running_ = false, jpeg_running_ = false;
};

}  // namespace hardware::amd_navi1x
