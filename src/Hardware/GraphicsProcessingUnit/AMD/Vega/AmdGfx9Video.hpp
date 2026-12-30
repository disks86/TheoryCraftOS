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

// The video engine of the Raven family: VCN 1.0 (Raven, Picasso) and VCN 1.0.1 (Raven2) with its decode ring, two encode rings and
// the JPEG 1.0 ring (docs/Hardware/AMD/Vega.md 13.2, 18 step 9), brought up with the VideoCodecs unit's sequences over this GPU's
// register BAR (UVD/VCN segments 0x7800 and 0x7E00, 4.2), its GTT and the APU SMU, in the order of VideoCodecs.md 7.1:
//
//   1. the firmware is the PSP's (8.2, the `_vcn` image of AmdGfx9PspLoad): window 0 is the address the PSP answered for it;
//   2. the VCPU buffer of VideoCodecs.md 9.2 (stack and context, no firmware part with a PSP load) and the four rings in GTT: decode,
//      encode 0 (general purpose) and encode 1 (low latency), 512 dwords each (7.1 step 3), and the JPEG ring with the 256 bytes of
//      its patch area after it (10.8.4);
//   3. the SMU powers VCN up (PowerUpVcn, argument 0; JPEG 1.0 comes with it);
//   4. the start of 7.6 without DPG (15.2: the Raven family has VCN power gating but no VCN DPG), clock gating per VCN MGCG (15.2), then
//      the JPEG 1.0 ring (7.6 step 21) and its 64-dword patch at wptr + the ring's dwords (VideoCodecs.Sequences.md 7);
//   5. the ring tests of VideoCodecs.md 18.6: decode (UVD_SCRATCH9 seeded, PACKET0 of its MMIO offset, UVD_RBC_RB_WPTR), each encode
//      ring (END, UVD_RB_WPTR / UVD_RB_WPTR2, the read pointer moves), JPEG (UVD_JPEG_PITCH seeded, PACKETJ by its absolute offset,
//      UVD_JRBC_RB_WPTR). VCN 1.0 rings take their write pointer in a register: no doorbells (4.2).
// A failure undoes what was done: the engine stopped (15.4, the tiles gated again), the SMU told to power VCN down, the buffers given
// back. stop(true) (suspend, reset) keeps the buffers for the next start: they are GTT memory, whose content survives a suspend.
//
// Interrupts (VideoCodecs.md 4.3): IH client VCN (0x10, the SOC15 client number Navi1x.md 13 gives for the same header); 124 decode,
// 119 + i encode ring i, 126 JPEG. route_video_interrupt() names the ring of an entry.
//
// On Vega 10, 12 and 20 the same object runs UVD 7 instead (AmdGfx9Uvd: start() and stop() hand over to it, running() reports it).
//
// Not here: job submission and the upper video interface, which need ring objects of the VideoCodecs unit over this unit's GTT (gap
// G-VIDEOSUBMIT); VCE 4 (gap G-VCE4START) and VCN 2.x (I1, still open); the MMSCH start of a VF (AmdGfx9Mmsch, this driver binds
// bare-metal functions only).
//
// Thread safety: start() and stop() run from the device's power path under its life-cycle serialisation; route_video_interrupt() is
// a pure function.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VideoTypes.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg10Ring.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kVcnSegments = 2;
inline constexpr uint32_t kVcnBases[kVcnSegments] = {0x7800, 0x7E00};   // 4.2: UVD / VCN on Raven
inline constexpr amd_video::IpVersion kVcn1Version{1, 0, 0};             // 1.0.0 and 1.0.1 run the same sequences (13.2)
inline constexpr uint32_t kJpeg10PatchBytes = amd_video::kJpeg10PatchDwords * 4;   // 256 (10.8.4)
inline constexpr uint8_t kIhClientVcn = 0x10;                           // SOC15 client UVD / VCN

// 13.2: whether a chip's video engine is the VCN 1.0 this class drives.
bool vcn1_chip(Chip chip);

// VideoCodecs.md 4.3: the ring an IH entry of client VCN names on VCN 1.0, or empty (another client, an unknown source).
[[nodiscard]] Optional<VideoRing> route_video_interrupt(const amd_core::IvEntry& iv);

class AmdGfx9Video {
 public:
  // `registers`: the register BAR (VCN at kVcnBases[segment] + dword).
  AmdGfx9Video(driver::IRegisterSpace& registers, driver::ITimeSource& time, IAmdGfx9VideoPlatform& platform);
  ~AmdGfx9Video() { stop(false); }
  AmdGfx9Video(const AmdGfx9Video&) = delete;
  AmdGfx9Video& operator=(const AmdGfx9Video&) = delete;

  // Steps 1-5 above (VCN 1.0), or AmdGfx9Uvd::start on a UVD 7 chip. kNone: every ring passed its test.
  [[nodiscard]] VideoStep start(const VideoInputs& inputs, VideoReport* report = nullptr);
  // The engine stopped (15.4) and powered down. `keep_buffers` (suspend, a reset): the buffers stay for the next start. Safe when not
  // started.
  void stop(bool keep_buffers);

  bool running() const { return running_ || uvd_.running(); }
  bool powered() const { return powered_; }
  bool buffers_held() const { return vcpu_.valid() || uvd_.buffers_held(); }
  // The UVD 7 engine of Vega 10/12/20 (idle on the other chips).
  const AmdGfx9Uvd& uvd() const { return uvd_; }
  const amd_video::AmdVideoVcnConfig& vcn_config() const { return config_; }
  // The JPEG ring's patch area starts at this dword of the JPEG ring buffer (valid after a start).
  uint64_t jpeg_patch_dword() const { return patch_dword_; }

 private:
  [[nodiscard]] VideoStep fail(VideoStep step, VideoReport& report);
  [[nodiscard]] bool get(GttBuffer& buffer, uint64_t bytes);
  void release(GttBuffer& buffer);
  void release_all();
  [[nodiscard]] VideoStep start_engine(const VideoInputs& inputs, VideoReport& report);
  [[nodiscard]] bool write_patch();
  [[nodiscard]] bool decode_ring_test();
  [[nodiscard]] bool encode_ring_test(uint32_t ring);
  [[nodiscard]] bool jpeg_ring_test();
  [[nodiscard]] bool write_ring(GttBuffer& ring, uint32_t ring_dwords, uint32_t* wptr, ArrayView<const uint32_t> words);
  void stop_engine();

  driver::ITimeSource& time_;
  IAmdGfx9VideoPlatform& platform_;
  amd_video::AmdVideoRegisters regs_;
  amd_video::AmdVideoVcn vcn_;
  amd_video::AmdVideoJpeg jpeg_;
  amd_video::AmdVideoVcnConfig config_;
  amd_video::AmdVideoJpegConfig jpeg_config_;
  AmdGfx9Uvd uvd_;
  GttBuffer vcpu_, decode_ring_, encode_ring_[2], jpeg_ring_;
  uint64_t vcpu_bytes_ = 0;
  uint64_t patch_dword_ = 0;
  uint32_t decode_wptr_ = 0, encode_wptr_[2] = {}, jpeg_wptr_ = 0;
  bool powered_ = false, running_ = false;
};

}  // namespace hardware::amd_gfx9
