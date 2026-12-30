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

// What the video engines of this unit share (docs/Hardware/AMD/Vega.md 13.2, 18 step 9): the platform the device gives them, the
// inputs of a start (the PSP's answers for the images of AmdGfx9PspLoad), and the report of where a start stopped. The engines are
// AmdGfx9Video (VCN 1.0 / JPEG 1.0 of the Raven family) and AmdGfx9Uvd (UVD 7.0 / 7.2 of Vega 10, 12 and 20), which AmdGfx9Video runs
// for the chips that have it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kVideoRingBytes = 2048;   // 512 dwords (VideoCodecs.md 7.1 step 3)
inline constexpr uint32_t kUvdMaxInstances = 2;     // Vega 20 (13.2: UVD 7.2 x2)

// The words of a video GTT buffer. GTT memory is DMA memory allocated with 4 KiB alignment (AmdGfx9Gtt::allocate) that lives until it
// is released, so a uint32_t view of it is aligned and valid for that lifetime; this is the only cast of the video engines.
inline ArrayView<uint32_t> video_words(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

enum class VideoRing : uint8_t { kDecode, kEncode0, kEncode1, kJpeg };
const char* video_ring_name(VideoRing ring);

// What the device gives the video engines.
class IAmdGfx9VideoPlatform {
 public:
  // A zeroed GTT buffer of `bytes` (whole 4 KiB pages, 4 KiB aligned). False: no memory.
  [[nodiscard]] virtual bool allocate_video(uint64_t bytes, GttBuffer* out) = 0;
  virtual void release_video(GttBuffer& buffer) = 0;
  // PowerUpVcn (`up`) or PowerDownVcn through the APU SMU. False: the SMU refused or did not answer. VCN 1.0 only: UVD 7 has no
  // driver-side power gating on Vega 10/12/20 (15.2), so nothing asks for it.
  [[nodiscard]] virtual bool vcn_power(bool up) = 0;

 protected:
  constexpr IAmdGfx9VideoPlatform() = default;
  ~IAmdGfx9VideoPlatform() = default;
};

enum class VideoStep : uint8_t {
  kNone,
  kAbsent,           // the chip has no video engine this unit builds (VCE 4, VCN 2.x: I1)
  kNoFirmware,       // no image, or the PSP did not load it (no address for window 0)
  kBadFirmware,      // the image's file did not parse (AmdGfx9PspLoad, D59 / D61)
  kOutOfMemory,
  kConfig,           // amd_video refused the configuration (report.engine)
  kPower,            // the SMU refused PowerUpVcn
  kVcnStart,         // report.engine
  kJpegStart,        // report.engine
  kDecodeRingTest,   // report.instance on UVD 7
  kEncodeRingTest,   // report.ring names the ring (and report.instance on UVD 7)
  kJpegRingTest,
  kNotReady,         // started twice
  kOldFirmware,      // UVD 7 firmware older than 1.80: 10 sessions, which the UVD 7 windows of VideoCodecs.md 7.4 do not take
  kHarvested,        // every UVD instance is fused off (UVD_PG0_CC_UVD_HARVESTING.UVD_DISABLE, 13.2)
  kDeviceLost,       // the harvest fuse read all-ones
  kUvdStart,         // report.engine and report.instance: AmdVideoUvd7 prepare or boot
};
const char* video_step_name(VideoStep step);

struct VideoReport {
  VideoStep step = VideoStep::kNone;
  amd_video::EngineStatus engine = amd_video::EngineStatus::Ok;
  VideoRing ring = VideoRing::kDecode;
  uint8_t instance = 0;              // UVD 7: the instance the step concerns
};

struct VideoInputs {
  Chip chip = Chip::kRaven;
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG (5.3)
  // VCN 1.0 (Raven family).
  uint64_t psp_vcn_address = 0;      // where the PSP placed the VCN image; 0: not loaded
  uint32_t vcn_ucode_bytes = 0;      // that image's size (checked against the layout only: the firmware itself stays with the PSP)
  bool vcn_bad = false;              // the `_vcn` file was there and did not parse
  // UVD 7 (Vega 10/12/20).
  uint64_t psp_uvd_address[kUvdMaxInstances] = {};   // the PSP's TMR address of UVD / UVD1; 0: not loaded
  uint32_t uvd_ucode_bytes = 0;      // the image's size (the firmware window, VideoCodecs.md 9.2)
  uint32_t uvd_version = 0;          // its ucode_version (8.3)
  bool uvd_bad = false;              // the `_uvd` file was there and did not parse
};

}  // namespace hardware::amd_gfx9
