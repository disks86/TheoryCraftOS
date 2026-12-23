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

// The upper interface of the AMD video unit over a UVD engine (docs/Hardware/DriverArchitecture.md 4.5; docs/Hardware/AMD/VideoCodecs.md
// sections 1.3, 10.4, 11 and 18 item 11): an IVideoCodecDevice over one UVD 3.1 to 7.x instance that the GPU family unit has brought up
// with the unit's sequences (AmdVideoUvd, AmdVideoUvd7) and whose decode ring it has attached.
//
// - Decoding runs on the engine through the existing UVD sessions of VideoCodec/AMD (AmdUvd6AvcDecoder, ...Hevc, Mpeg2, Vc1, Mpeg4),
//   unchanged, on an AmdUvd6Ring built over AmdVideoUvdDecodeBridge, which carries every job to the instance's decode ring in that
//   engine's form (physical mode through the 10.4 checker, or VM mode; see AmdVideoUvdBridge.hpp). Their buffers come from the work memory
//   the family unit hands over.
// - A codec goes to the engine only if the chip's capability table (1.3) lists it for decoding and its self-test (AmdVcnSelfTest: a stream
//   decoded by the engine and compared with the CPU's pictures, or for MPEG-4 with FFmpeg's) passes on this engine. H.264 goes first:
//   when it fails, nothing is given to the engine. After H.265 passed, its Main 10 test lets sessions take ten-bit streams; after VC-1
//   passed, its interlaced test lets sessions take interlaced sequences. A test whose job the engine never finished leaves the ring wedged:
//   everything stays on the CPU until enable_decode() is called again after the family unit has reset the engine. A job the bridge itself
//   refused (the 10.4 checker, an IB it cannot carry) never reached the engine: the ring is made again as soon as no session of the engine
//   is open (between the self-tests, and in create_decoder()), and only the codec or stream concerned stays on the CPU.
// - H.264 encoding runs on the chip's VCE engine once enable_encode() has passed its self-test (AmdVideoVceEncodeEngine: the existing
//   AmdVce3Encoder sessions over AmdVideoVceEncodeBridge on the VCE ring of the unit).
// - H.265 encoding runs on the UVD-ENC encoder of UVD 6.3 / 7 (Polaris 10/11/12 and VegaM with firmware 1.130.16 or newer, the Vegas)
//   once enable_uvd_encode() has passed its self-test (AmdVideoUvdEncEngine, AmdVideoUvdEncSession.hpp).
// - Every other session (the codecs the engine does not take, a stream a session refuses, a second session while one holds the engine's
//   work memory, the other encoders) runs on the CPU through SoftwareVideoCodec.
//
// The sessions send what Mesa sends from Tonga on (stream type H264_PERF; the session context of Polaris and later, which the bridge leaves
// out in physical mode). Whether the UVD 3.1 / 4.2 firmware takes those messages is what their self-tests decide (status file, open gaps).
//
// Order: the family unit starts the instance and attaches its decode ring, then calls enable_decode(); it starts the VCE instance and
// attaches its ring 0, then calls enable_encode(); on a chip with UVD-ENC it attaches the instance's UVD-ENC ring 0 and calls
// enable_uvd_encode(). Before it stops, suspends or resets an engine it closes every session made here and
// calls disable_decode(), disable_encode() or disable_uvd_encode() (shutdown() does all three).
//
// Thread safety: create_decoder() and the enable/disable calls take the device's kernel::Mutex; a session made here is used by one thread
// at a time (IVideoDecoder's rule), and only one session holds the engine at a time (AmdVcnWorkMemory's lease).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6AvcDecoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6Ring.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdEncSession.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceEncode.hpp"
#include "Hardware/VideoCodec/Software/SoftwareVideoCodec.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

struct AmdVideoUvdDeviceConfig {
  Chip chip = Chip::Count;           // the chip (its UVD version, capability table and IB mode)
  AmdVideoRing* ring = nullptr;      // started and attached: the instance's decode ring
  // Physical mode (uvd_vm_mode(chip) false): the checker's view of the engine.
  uint64_t vcpu_buffer = 0;          // the VCPU buffer's MC address (256 MB segment rule of UVD 3.1 / 4.2)
  bool context_buffer = false;       // the firmware has the H.264-perf context buffer (8.3)
  uint32_t max_sessions = 10;        // 10 or 40 (8.3)
  // Memory the sessions' buffers come from: `work_bytes` at MC address `work_gpu` and CPU physical address `work_physical`, page aligned,
  // mapped through `mapper` (which refuses memory the OS owns).
  IRegisterMapper* mapper = nullptr;
  uint64_t work_gpu = 0, work_physical = 0, work_bytes = 0;
};

class AmdVideoUvdCodecDevice final : public SoftwareVideoCodec {
 public:
  // The codecs a session here can run on the engine, in test order (H.264 first).
  static constexpr VideoCodec kEngineCodecs[] = {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Mpeg2, VideoCodec::Vc1, VideoCodec::Mpeg4};

  AmdVideoUvdCodecDevice(allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~AmdVideoUvdCodecDevice();
  AmdVideoUvdCodecDevice(const AmdVideoUvdCodecDevice&) = delete;
  AmdVideoUvdCodecDevice& operator=(const AmdVideoUvdCodecDevice&) = delete;

  // Sets up the bridge, the work memory and the AmdUvd6Ring, then runs the self-test of every codec the capability table lists, H.264
  // first, then the Main 10 and interlaced VC-1 tests.
  [[nodiscard]] DecodeEnable enable_decode(const AmdVideoUvdDeviceConfig& config);
  // Every session goes to the CPU again; the bridge and the work memory are given up. Every session made by create_decoder() must be
  // closed first.
  void disable_decode();
  uint32_t engine_decode_codecs() const { return __atomic_load_n(&table_codecs_, __ATOMIC_ACQUIRE); }
  uint32_t engine_ready_codecs() const { return __atomic_load_n(&info_.accelerated_decode_codecs, __ATOMIC_ACQUIRE); }
  // H.265 sessions take ten-bit streams; VC-1 sessions take interlaced sequences (their extra tests passed).
  bool hevc10_ready() const { return __atomic_load_n(&hevc10_ready_, __ATOMIC_ACQUIRE); }
  bool vc1_interlaced_ready() const { return __atomic_load_n(&vc1_interlaced_ready_, __ATOMIC_ACQUIRE); }
  bool decode_running() const;
  // Sessions made by create_decoder() that run on the engine and are still open.
  uint32_t open_engine_sessions() const { return __atomic_load_n(&open_sessions_, __ATOMIC_ACQUIRE); }
  const AmdVideoUvdDecodeBridge* bridge() const { return bridge_.get(); }

  // Sets up H.264 encoding on the chip's VCE engine and runs its self-test (AmdVideoVceEncodeEngine::enable).
  [[nodiscard]] EncodeEnable enable_encode(const AmdVideoVceEncodeConfig& config);
  // Encoding goes to the CPU again. Every session made by create_encoder() on the engine must be closed first.
  void disable_encode();
  const AmdVideoVceEncodeEngine& encode_engine() const { return encode_; }

  // Sets up H.265 encoding on the UVD-ENC encoder and runs its self-test (AmdVideoUvdEncEngine::enable).
  [[nodiscard]] EncodeEnable enable_uvd_encode(const AmdVideoUvdEncConfig& config);
  // H.265 encoding goes to the CPU again. Every H.265 session made by create_encoder() on the engine must be closed first.
  void disable_uvd_encode();
  const AmdVideoUvdEncEngine& uvd_encode_engine() const { return uvd_enc_; }

  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* name() const override { return "AMD video engine (UVD)"; }
  void shutdown() override {
    disable_decode();
    disable_encode();
    disable_uvd_encode();
  }
  const char* engine_summary() const override { return summary_.c_str(); }

 private:
  enum class TestOutcome : uint8_t { Passed, Failed, Wedged };
  class Session;
  // After a test or a session wedged the AmdUvd6Ring: a refusal of the bridge (nothing reached the engine) is undone by a new ring, the
  // checker's stale handles released and the work memory given back. mutex_ held, no engine session open. False: the engine failed.
  [[nodiscard]] bool recover_refused_ring();
  // The outcome of a test whose result was `passed`: Wedged only when the engine itself failed (a refusal is undone and counts as Failed).
  TestOutcome outcome(bool passed);
  TestOutcome self_test(VideoCodec codec);
  TestOutcome hevc10_test();
  TestOutcome vc1_interlaced_test();
  UniquePointer<IVideoDecoder> engine_session(const DecoderConfig& config);
  void tear_down();
  void refresh_summary(const char* note);
  void refresh_encode_codecs();

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  UniquePointer<AmdVideoUvdDecodeBridge> bridge_;
  UniquePointer<AmdUvd6Ring> ring_;
  AmdVideoWindowResolver resolver_;
  AmdVcnWorkMemory work_;
  AmdUvd6AvcDecoder::Engine engine_;
  uint32_t table_codecs_ = 0;
  uint32_t next_stream_handle_ = 1;
  bool hevc10_ready_ = false, vc1_interlaced_ready_ = false;
  uint32_t open_sessions_ = 0;   // atomic
  UvdModel model_ = UvdModel::None;
  IpVersion uvd_;
  AmdVideoVceEncodeEngine encode_;
  AmdVideoUvdEncEngine uvd_enc_;
  const char* decode_note_ = "";   // the decode part of the summary (mutex_)
  FixedString<255> summary_;
};

}  // namespace hardware::amd_video
