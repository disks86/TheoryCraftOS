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

// The upper video interface of a Navi 4x (docs/Hardware/DriverArchitecture.md 4.5; Navi4x.md 13.1; VideoCodecs.md 1.3, 10.7, 15.5,
// 18 item 11): the driver instance's video_codec(), an IVideoCodecDevice over the VCN 5.0.0 instance that AmdNavi4xVideo brought up.
//
// The work is the VideoCodecs unit's amd_video::AmdVideoCodecDevice: decoding on the instance's unified ring with the VCN 4+ package and
// its signature, H.264 and H.265 encoding on the same ring, each codec only where the capability table (with the instance's VCN_INFO
// codec-disable fuses) lists it and its self-test passed, every other session on the CPU. This class adds what the family unit owes it:
//
//   - video_up() (after the engines' start, resume and a recovered reset of the instance): CPU-visible video memory for the decode and the
//     encode sessions (kDecodeWorkBytes, kEncodeWorkBytes, from IAmdNavi4xVideoWork), then enable_decode() and enable_encode();
//   - video_down() (before a stop, a suspend, BACO, or a reset of the instance): every session it gave the engine is ended first, as
//     AmdVideoCodecDevice requires before disable_decode() / disable_encode(), then both are given up and the memory goes back.
//
// Sessions survive that. create_decoder() / create_encoder() hand out a session object of this class that holds the real session; when
// video goes down, the real session of every engine-backed one is closed (its counters kept). Its next submit() opens a new one through
// the device as it then is (the CPU while video is down; again the engine when it is up), so a session behaves as after reset(): the
// pictures in flight are lost and the decoder waits for the next keyframe (an encoder starts a new stream with a keyframe). A session
// made while video was down runs on the CPU and is never ended. The pictures and packets an engine-backed session gives out are copied
// into the session object's own memory, so they stay valid until the next call on that session even if video goes down in between.
//
// One engine session per direction at a time (the work memory's lease): while one lives, further sessions of that direction are made on
// the CPU without asking the device (a VCN session refused the lease resets the shared work memory when it is destroyed: R8).
//
// Lifetime: sessions hold a shared reference to the state (SharedPointer<Core>), so one that outlives this object (and the driver
// instance) stays safe: its engine session is ended in the destructor, and later calls run on the CPU device kept alive with it.
//
// Locks (in this order only): `transition` (video_up/down) > `registry` (the Hive of sessions) > a session's lock > `gate` (the engine
// state, held while a real session is made and while the engine path is set up or given up) > AmdVideoCodecDevice's own mutex. A
// session's calls take only its own lock (and the gate when they open a new real session), so sessions on different threads run in
// parallel; video_down() waits for a session's call in progress to return.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// What came of the last video_up().
enum class VideoCodecState : uint8_t {
  kDown,          // no video_up() yet, or video_down() since
  kNoInstance,    // video runs without a started VCN instance
  kNoMemory,      // the decode work memory could not be had (no mapper, or video memory full): every session on the CPU
  kUp,            // enable_decode() / enable_encode() ran (decode_result() / encode_result() say what they gave)
};
const char* video_codec_state_name(VideoCodecState state);

class AmdNavi4xVideoCodec final : public IVideoCodecDevice, public IAmdNavi4xVideoClient {
 public:
  static constexpr uint64_t kDecodeWorkBytes = 48ull << 20;   // one 4K H.264 / HEVC / AV1 session's DPB, messages and bitstream
  static constexpr uint64_t kEncodeWorkBytes = 32ull << 20;   // one encode session's reconstructed pictures and output
  static_assert(kDecodeWorkBytes % kVideoWorkAlignment == 0 && kEncodeWorkBytes % kVideoWorkAlignment == 0,
                "work memory is a multiple of the engines' alignment");

  AmdNavi4xVideoCodec(allocators::IAllocator& allocator, driver::ITimeSource& time, const VideoCodecFacts& facts);
  ~AmdNavi4xVideoCodec() override;
  AmdNavi4xVideoCodec(const AmdNavi4xVideoCodec&) = delete;
  AmdNavi4xVideoCodec& operator=(const AmdNavi4xVideoCodec&) = delete;

  // IHardware
  const char* name() const override { return "AMD Navi 4x video (VCN 5.0)"; }
  bool initialize() override { return true; }
  void shutdown() override { video_down(); }

  // IVideoCodecDevice
  const VideoCodecInfo& info() const override;
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override;
  bool gpu_location(PciAddress* out) const override;
  uint64_t gpu_memory_bytes() const override { return facts_.vram_bytes; }

  // IAmdNavi4xVideoClient
  void video_up(AmdNavi4xVideo& video, IAmdNavi4xVideoWork& work) override;
  void video_down() override;
  IVideoCodecDevice* codec_device() override { return this; }

  VideoCodecState state() const;
  amd_video::DecodeEnable decode_result() const;
  amd_video::EncodeEnable encode_result() const;
  uint32_t instance() const;
  // Sessions handed out and still alive; real sessions ended by video_down() so far.
  uint64_t sessions() const;
  uint64_t ended_sessions() const;
  // The device underneath (diagnostics and the tests).
  const amd_video::AmdVideoCodecDevice& device() const;

  struct Core;
  struct Session;

 private:
  void down_locked(Core& core);

  allocators::IAllocator& allocator_;
  VideoCodecFacts facts_;
  SharedPointer<Core> core_;
};

// The factory the registration hands the driver instance (a VideoClientFactory).
UniquePointer<IAmdNavi4xVideoClient> create_amd_navi4x_video_codec(allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                                   const VideoCodecFacts& facts);

}  // namespace hardware::amd_navi4x
