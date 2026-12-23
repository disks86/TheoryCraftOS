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

// The upper interface of the AMD video unit (docs/Hardware/DriverArchitecture.md 4.5; docs/Hardware/AMD/VideoCodecs.md sections 1.3, 10.4,
// 10.7, 18 item 11): an IVideoCodecDevice over one VCN instance that the GPU family unit has brought up with the unit's sequences.
//
// - Decoding runs on the engine through the existing VCN sessions of VideoCodec/AMD (AmdVcnAvcDecoder, ...Hevc, Vp9, Av1, Mpeg2, Vc1),
//   unchanged, on an AmdVcn1Ring built over AmdVideoDecodeBridge, which carries every job to the instance's decode ring (VCN 1.0 to 3.x)
//   or unified ring (VCN 4+) of the unit in that engine's IB form. Their buffers come from the work memory the family unit hands over.
// - A codec is given to the engine only if the instance's capability table (1.3, with its codec-disable mask) lists it for decoding and
//   its self-test (AmdVcnSelfTest: a stream decoded by the engine and by the CPU, compared) passes on this engine. H.264 goes first: when
//   it fails, nothing is given to the engine. A test whose job the engine never finished leaves the ring wedged: everything stays on the
//   CPU from then on, until enable_decode() is called again after the family unit has reset the engine.
// - H.264 and H.265 encoding run on the instance's encoder once enable_encode() has passed each codec's self-test (AmdVideoVcnEncodeEngine:
//   the sessions of AmdVideoVcnSession, written over the unit's VCN encode task builder, on the encode ring of VCN 1.0-3.x or the unified
//   ring of VCN 4+), each only where the capability table lists it.
// - Every other session (the codecs the engine does not take, a stream a session refuses, a second session while one holds the engine's
//   work memory, every other encoder) runs on the CPU through SoftwareVideoCodec; info().accelerated stays false and
//   info().accelerated_decode_codecs / accelerated_encode_codecs name what runs on the engine.
//
// Order: the family unit starts the instance and attaches its rings, then calls enable_decode() and enable_encode(); before it stops,
// suspends or resets the engine it closes every session made here and calls disable_decode() and disable_encode() (shutdown() does both).
//
// Thread safety: create_decoder() and the enable/disable calls take the device's kernel::Mutex; a session made here is used by one thread
// at a time (IVideoDecoder's rule), and only one session holds the engine at a time (AmdVcnWorkMemory's lease).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnAvcDecoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnSession.hpp"
#include "Hardware/VideoCodec/Software/SoftwareVideoCodec.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

struct AmdVideoCodecDeviceConfig {
  IpVersion vcn;                     // the instance's VCN version (IP discovery)
  uint32_t instance = 0;
  uint32_t codec_disable_mask = 0;   // the instance's VCN_INFO codec-disable mask (kCodecDisable*)
  AmdVideoRing* ring = nullptr;      // started and attached: the decode ring (VCN 1-3) or the unified ring (VCN 4+)
  bool signature = false;            // VCN 4+: unified IBs with the signature packet
  // Memory the sessions' buffers come from: `work_bytes` at MC address `work_gpu` and CPU physical address `work_physical`, page aligned,
  // mapped piece by piece through `mapper` (which refuses memory the OS owns).
  IRegisterMapper* mapper = nullptr;
  uint64_t work_gpu = 0, work_physical = 0, work_bytes = 0;
};

// What came of enable_decode().
enum class DecodeEnable : uint8_t {
  Enabled,        // at least H.264 runs on the engine
  BadConfig,      // no decode path for this version, no ring, a ring of the wrong flavor, no capability table, or no work memory
  NoMemory,
  NoDecode,       // the capability table lists no codec a session here can run (or H.264 is not among them)
  TestFailed,     // the H.264 self-test failed with the engine still answering: everything stays on the CPU
  EngineFailed,   // a job of the self-test never finished: the ring is wedged, everything stays on the CPU
};
const char* decode_enable_name(DecodeEnable result);

class AmdVideoCodecDevice final : public SoftwareVideoCodec {
 public:
  // The codecs a session here can run on the engine, in test order (H.264 first).
  static constexpr VideoCodec kEngineCodecs[] = {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Vp9, VideoCodec::Av1, VideoCodec::Mpeg2,
                                                 VideoCodec::Vc1};

  AmdVideoCodecDevice(allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~AmdVideoCodecDevice();
  AmdVideoCodecDevice(const AmdVideoCodecDevice&) = delete;
  AmdVideoCodecDevice& operator=(const AmdVideoCodecDevice&) = delete;

  // Sets up the bridge, the work memory and the AmdVcn1Ring, then runs the self-test of every codec the capability table lists, H.264 first.
  [[nodiscard]] DecodeEnable enable_decode(const AmdVideoCodecDeviceConfig& config);
  // Every session goes to the CPU again; the bridge and the work memory are given up. Every session made by create_decoder() must be
  // closed first.
  void disable_decode();
  // The codecs the capability table lets the engine decode (codec_mask bits, within kEngineCodecs), and those that passed their test.
  uint32_t engine_decode_codecs() const { return __atomic_load_n(&table_codecs_, __ATOMIC_ACQUIRE); }
  uint32_t engine_ready_codecs() const { return __atomic_load_n(&info_.accelerated_decode_codecs, __ATOMIC_ACQUIRE); }
  // The engine path is set up and its ring has not given up.
  bool decode_running() const;
  // The bridge of the engine path (null when it is not set up), for diagnostics.
  const AmdVideoDecodeBridge* bridge() const { return bridge_.get(); }

  // Sets up H.264 and H.265 encoding on the instance's encoder and runs their self-tests (AmdVideoVcnEncodeEngine::enable).
  [[nodiscard]] EncodeEnable enable_encode(const AmdVideoVcnEncodeConfig& config);
  // Encoding goes to the CPU again. Every session made by create_encoder() on the engine must be closed first.
  void disable_encode();
  const AmdVideoVcnEncodeEngine& encode_engine() const { return encode_; }

  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* name() const override { return "AMD video engine (VCN)"; }
  void shutdown() override {
    disable_decode();
    disable_encode();
  }
  const char* engine_summary() const override { return summary_.c_str(); }

 private:
  // The self-test of one codec; true when it passed.
  enum class TestOutcome : uint8_t { Passed, Failed, Wedged };
  TestOutcome self_test(VideoCodec codec);
  void tear_down();
  void refresh_summary(const char* note);

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  UniquePointer<AmdVideoDecodeBridge> bridge_;
  UniquePointer<AmdVcn1Ring> ring_;
  AmdVcnWorkMemory work_;
  AmdVcnAvcDecoder::Engine engine_;
  uint32_t table_codecs_ = 0;
  uint32_t next_stream_handle_ = 1;
  IpVersion vcn_;
  AmdVideoVcnEncodeEngine encode_;
  const char* decode_note_ = "decode engine not set up";
  FixedString<255> summary_;
};

}  // namespace hardware::amd_video
