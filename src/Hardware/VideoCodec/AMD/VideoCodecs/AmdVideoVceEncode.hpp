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

// H.264 encode sessions on a VCE engine (docs/Hardware/AMD/VideoCodecs.md sections 1.3, 8.3, 10.5 and 18 item 11), for the pre-VCN chips
// whose upper interface is AmdVideoUvdCodecDevice.
//
// - Sessions are the existing AmdVce3Encoder of VideoCodec/AMD (Mesa's radeon_vce task packets: session, create, the configuration,
//   feedback, encode, destroy; Baseline I and P pictures at a fixed quantiser), unchanged, on an AmdVce3Ring built over
//   AmdVideoVceEncodeBridge, which carries every task to the instance's VCE ring of the unit in that engine's form (physical mode through
//   the 10.5 checker with its relocations, or VM mode). Their buffers come from the work memory the family unit hands over.
// - The engine takes sessions only when the chip's capability table (1.3) lists H.264 for encoding and the encode self-test passed: three
//   pictures (an IDR and two P pictures of a moving square on a gradient) go through the engine and come back through the CPU's H.264
//   decoder, and each must be close to its source (mean squared luma error at most kMaxSelfTestError). Sessions larger than the table's
//   maximum, of another codec, or while one session holds the engine's work memory, are not made here (the device runs them on the CPU).
// - A test or session whose job the engine never finished leaves the ring wedged: nothing more goes to the engine until enable() is called
//   again after the family unit reset it. A job the bridge itself refused never reached the engine: the ring is made again as soon as no
//   session of the engine is open.
//
// Whether the VCE 1.0 / 2.0 / 3.0 firmware of the physical-mode chips takes the task packets of the VCE 3.4 firmware (Mesa's fw_version 52
// layout) is what the self-test decides on each engine (status file, open gaps).
//
// Thread safety: enable(), disable() and create_encoder() take the engine's kernel::Mutex; a session is used by one thread at a time
// (IVideoEncoder's rule), and only one session holds the engine at a time (AmdVcnWorkMemory's lease).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/AmdVce3Encoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVce3Ring.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceBridge.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

struct AmdVideoVceEncodeConfig {
  Chip chip = Chip::Count;           // the chip (its VCE version, capability table and IB mode)
  AmdVideoRing* ring = nullptr;      // started and attached: ring 0 of the VCE instance (flavor Vce in physical mode, VceVm in VM mode)
  // Memory the sessions' buffers come from: `work_bytes` at MC address `work_gpu` and CPU physical address `work_physical`, page aligned,
  // mapped through `mapper`. Physical mode: below 4 GiB in the engine's address space (9.1), the checker refuses anything else.
  IRegisterMapper* mapper = nullptr;
  uint64_t work_gpu = 0, work_physical = 0, work_bytes = 0;
};

class AmdVideoVceEncodeEngine {
 public:
  static constexpr uint32_t kSelfTestWidth = 64, kSelfTestHeight = 48, kSelfTestPictures = 3;
  static constexpr uint32_t kMaxSelfTestError = 160;   // mean squared luma error (about 26 dB)

  AmdVideoVceEncodeEngine(allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~AmdVideoVceEncodeEngine();
  AmdVideoVceEncodeEngine(const AmdVideoVceEncodeEngine&) = delete;
  AmdVideoVceEncodeEngine& operator=(const AmdVideoVceEncodeEngine&) = delete;

  // Sets up the bridge, the work memory and the AmdVce3Ring, then runs the self-test.
  [[nodiscard]] EncodeEnable enable(const AmdVideoVceEncodeConfig& config);
  // Gives up the bridge and the work memory. Every session made by create_encoder() must be closed first.
  void disable();
  // H.264 sessions go to the engine.
  bool ready() const { return __atomic_load_n(&ready_, __ATOMIC_ACQUIRE); }
  bool running() const;
  // Sessions made by create_encoder() that are still open.
  uint32_t open_sessions() const { return __atomic_load_n(&open_sessions_, __ATOMIC_ACQUIRE); }
  const AmdVideoVceEncodeBridge* bridge() const { return bridge_.get(); }
  IpVersion version() const { return vce_; }
  // What the engine is doing, for the device's summary.
  const char* status() const { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }

  // An H.264 session on the engine, or none: not ready, a wedged ring, the engine taken by another session, a codec other than H.264, a
  // picture larger than the capability table's maximum, or a configuration AmdVce3Encoder does not take.
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config);

 private:
  enum class TestOutcome : uint8_t { Passed, Failed, Wedged };
  class Session;
  // After a test or a session wedged the AmdVce3Ring: a refusal of the bridge is undone by a new ring, the checker's stale sessions
  // released and the work memory given back. mutex_ held, no session open. False: the engine itself failed.
  [[nodiscard]] bool recover_refused_ring();
  TestOutcome self_test();
  void tear_down();
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  UniquePointer<AmdVideoVceEncodeBridge> bridge_;
  UniquePointer<AmdVce3Ring> ring_;
  AmdVideoWindowResolver resolver_;
  AmdVcnWorkMemory work_;
  CodecCap caps_;
  uint32_t next_stream_handle_ = 0;
  uint32_t open_sessions_ = 0;   // atomic
  bool ready_ = false;           // atomic
  IpVersion vce_;
  const char* status_ = "encode engine not set up";   // atomic (a string literal)
};

}  // namespace hardware::amd_video
